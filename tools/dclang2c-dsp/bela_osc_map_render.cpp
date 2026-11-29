#include <Bela.h>

#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

#ifndef DCLANG_COMPILED_SR
#error "Bela builds must define DCLANG_COMPILED_SR"
#endif

extern "C" {
void dclang2c_init(void);
void dclang2c_render(float *output, size_t frames);
int dclang2c_control_index(const char *name);
float dclang2c_get_float(unsigned int index);
void dclang2c_set_float(unsigned int index, float value);
}

static constexpr size_t MAX_CONTROLS = 64;
static constexpr size_t CONTROL_TEXT = 256;

struct Control {
    char path[CONTROL_TEXT];
    char name[CONTROL_TEXT];
    float minimum;
    float maximum;
    int index;
    std::atomic<uint32_t> bits;
    std::atomic<uint32_t> revision;
    uint32_t appliedRevision;
};

static Control controls[MAX_CONTROLS];
static size_t controlCount;
static unsigned int receiverPort;
static int receiverSocket = -1;
static pthread_t receiverThread;
static std::atomic<bool> receiverRunning{false};
static std::atomic<bool> playbackStarted{false};
static bool waitForOsc;
static std::vector<float> block;

static uint32_t floatToBits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static float bitsToFloat(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static size_t oscStringSize(const unsigned char *packet, size_t bytes,
                            size_t offset)
{
    if (offset >= bytes)
        return 0;
    const void *end = memchr(packet + offset, 0, bytes - offset);
    if (!end)
        return 0;
    size_t length = static_cast<const unsigned char *>(end) - packet - offset;
    size_t padded = (length + 4) & ~size_t(3);
    return padded <= bytes - offset ? padded : 0;
}

static size_t oscPutString(unsigned char *packet, size_t capacity,
                           size_t offset, const char *value)
{
    size_t length = strlen(value);
    size_t padded = (length + 4) & ~size_t(3);
    if (offset + padded > capacity)
        return 0;
    memcpy(packet + offset, value, length);
    memset(packet + offset + length, 0, padded - length);
    return offset + padded;
}

static size_t oscPutFloat(unsigned char *packet, size_t capacity,
                          size_t offset, float value)
{
    if (offset + 4 > capacity)
        return 0;
    uint32_t bits = htonl(floatToBits(value));
    memcpy(packet + offset, &bits, sizeof(bits));
    return offset + 4;
}

static Control *findControl(const char *path)
{
    for (size_t i = 0; i < controlCount; ++i)
        if (strcmp(path, controls[i].path) == 0)
            return &controls[i];
    return nullptr;
}

static void sendControlDescription(Control *control, sockaddr_in peer)
{
    unsigned char packet[CONTROL_TEXT + 16];
    size_t offset = oscPutString(packet, sizeof(packet), 0, control->path);
    if (offset)
        offset = oscPutString(packet, sizeof(packet), offset, ",fff");
    if (offset)
        offset = oscPutFloat(packet, sizeof(packet), offset,
                             bitsToFloat(control->bits.load(std::memory_order_acquire)));
    if (offset)
        offset = oscPutFloat(packet, sizeof(packet), offset, control->minimum);
    if (offset)
        offset = oscPutFloat(packet, sizeof(packet), offset, control->maximum);
    if (!offset)
        return;
    peer.sin_port = htons(receiverPort + 1);
    sendto(receiverSocket, packet, offset, 0,
           reinterpret_cast<sockaddr *>(&peer), sizeof(peer));
}

static void acceptPacket(const unsigned char *packet, size_t bytes,
                         sockaddr_in peer)
{
    size_t pathSize = oscStringSize(packet, bytes, 0);
    if (!pathSize)
        return;
    size_t typeSize = oscStringSize(packet, bytes, pathSize);
    if (!typeSize)
        return;
    const char *path = reinterpret_cast<const char *>(packet);
    Control *control = findControl(path);
    const char *types = reinterpret_cast<const char *>(packet + pathSize);
    size_t argument = pathSize + typeSize;
    if (control && strcmp(types, ",f") == 0 && argument + 4 <= bytes) {
        uint32_t networkBits;
        memcpy(&networkBits, packet + argument, sizeof(networkBits));
        float value = bitsToFloat(ntohl(networkBits));
        if (!std::isfinite(value))
            return;
        if (value < control->minimum)
            value = control->minimum;
        if (value > control->maximum)
            value = control->maximum;
        control->bits.store(floatToBits(value), std::memory_order_release);
        control->revision.fetch_add(1, std::memory_order_release);
        playbackStarted.store(true, std::memory_order_release);
    } else if (strcmp(types, ",s") == 0) {
        size_t valueSize = oscStringSize(packet, bytes, argument);
        if (!valueSize || strcmp(reinterpret_cast<const char *>(packet + argument),
                                 "get") != 0)
            return;
        if (control) {
            playbackStarted.store(true, std::memory_order_release);
            sendControlDescription(control, peer);
            return;
        }
        const size_t prefixLength = strlen(path);
        for (size_t i = 0; i < controlCount; ++i) {
            const char *endpoint = controls[i].path;
            if (strcmp(path, "/") == 0 ||
                (strncmp(path, endpoint, prefixLength) == 0 && endpoint[prefixLength] == '/')) {
                playbackStarted.store(true, std::memory_order_release);
                sendControlDescription(&controls[i], peer);
            }
        }
    }
}

static void *receiveOsc(void *)
{
    unsigned char packet[CONTROL_TEXT + 16];
    while (receiverRunning.load(std::memory_order_acquire)) {
        sockaddr_in peer{};
        socklen_t peerSize = sizeof(peer);
        ssize_t bytes = recvfrom(receiverSocket, packet, sizeof(packet), 0,
                                 reinterpret_cast<sockaddr *>(&peer), &peerSize);
        if (bytes > 0)
            acceptPacket(packet, static_cast<size_t>(bytes), peer);
        else if (bytes < 0 && errno != EINTR && receiverRunning.load())
            break;
    }
    return nullptr;
}

static std::string controlConfigPath()
{
    char executable[PATH_MAX];
    ssize_t length = readlink("/proc/self/exe", executable, sizeof(executable) - 1);
    if (length <= 0)
        return "dclang-osc.conf";
    executable[length] = '\0';
    char *slash = strrchr(executable, '/');
    if (!slash)
        return "dclang-osc.conf";
    slash[1] = '\0';
    return std::string(executable) + "dclang-osc.conf";
}

static bool loadControls()
{
    const std::string path = controlConfigPath();
    FILE *file = fopen(path.c_str(), "r");
    if (!file) {
        rt_fprintf(stderr, "Unable to open OSC control config %s: %s\n",
                   path.c_str(), strerror(errno));
        return false;
    }
    char line[1024];
    unsigned int lineNumber = 0;
    while (fgets(line, sizeof(line), file)) {
        ++lineNumber;
        char *cursor = line;
        while (*cursor == ' ' || *cursor == '\t')
            ++cursor;
        if (*cursor == '#' || *cursor == '\n' || *cursor == '\0')
            continue;
        constexpr char waitDirective[] = "wait-for-osc";
        constexpr size_t waitLength = sizeof(waitDirective) - 1;
        if (strncmp(cursor, waitDirective, waitLength) == 0 &&
            cursor[waitLength + strspn(cursor + waitLength, " \t\r\n")] == '\0') {
            waitForOsc = true;
            continue;
        }
        if (controlCount == MAX_CONTROLS) {
            rt_fprintf(stderr, "%s: too many controls (maximum %u)\n",
                       path.c_str(), static_cast<unsigned int>(MAX_CONTROLS));
            fclose(file);
            return false;
        }
        Control *control = &controls[controlCount];
        unsigned int port;
        double minimum;
        double maximum;
        char extra;
        int fields = sscanf(cursor, "%u %255s %255s %lf %lf %c", &port,
                            control->path, control->name, &minimum, &maximum,
                            &extra);
        if (fields != 5 || port == 0 || port >= 65535 || control->path[0] != '/' ||
            !std::isfinite(static_cast<float>(minimum)) ||
            !std::isfinite(static_cast<float>(maximum)) || minimum > maximum) {
            rt_fprintf(stderr, "%s:%u: expected: port /path variable min max\n",
                       path.c_str(), lineNumber);
            fclose(file);
            return false;
        }
        if (controlCount == 0)
            receiverPort = port;
        else if (port != receiverPort) {
            rt_fprintf(stderr, "%s:%u: all controls must use UDP port %u\n",
                       path.c_str(), lineNumber, receiverPort);
            fclose(file);
            return false;
        }
        control->minimum = static_cast<float>(minimum);
        control->maximum = static_cast<float>(maximum);
        control->index = dclang2c_control_index(control->name);
        if (control->index < 0) {
            rt_fprintf(stderr, "%s: generated DSP has no variable named %s\n",
                       path.c_str(), control->name);
            fclose(file);
            return false;
        }
        control->bits.store(floatToBits(dclang2c_get_float(control->index)),
                            std::memory_order_relaxed);
        control->revision.store(0, std::memory_order_relaxed);
        control->appliedRevision = 0;
        ++controlCount;
    }
    bool ok = !ferror(file) && controlCount > 0;
    fclose(file);
    return ok;
}

static bool startReceiver()
{
    receiverSocket = socket(AF_INET, SOCK_DGRAM, 0);
    if (receiverSocket < 0)
        return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(receiverPort);
    if (bind(receiverSocket, reinterpret_cast<sockaddr *>(&address),
             sizeof(address)) < 0) {
        close(receiverSocket);
        receiverSocket = -1;
        return false;
    }
    receiverRunning.store(true, std::memory_order_release);
    if (pthread_create(&receiverThread, nullptr, receiveOsc, nullptr) != 0) {
        receiverRunning.store(false);
        close(receiverSocket);
        receiverSocket = -1;
        return false;
    }
    return true;
}

bool setup(BelaContext *context, void *)
{
    if (context->audioOutChannels < 2)
        return false;
    if (context->audioSampleRate != DCLANG_COMPILED_SR) {
        rt_fprintf(stderr,
                   "Generated DSP rate %u Hz does not match Bela rate %.0f Hz\n",
                   static_cast<unsigned int>(DCLANG_COMPILED_SR),
                   context->audioSampleRate);
        return false;
    }
    block.resize(2 * context->audioFrames);
    dclang2c_init();
    controlCount = 0;
    waitForOsc = false;
    if (!loadControls())
        return false;
    playbackStarted.store(!waitForOsc, std::memory_order_relaxed);
    if (!startReceiver()) {
        rt_fprintf(stderr, "Unable to start OSC receiver on UDP port %u: %s\n",
                   receiverPort, strerror(errno));
        return false;
    }
    rt_printf("OSC controls listening on UDP port %u\n", receiverPort);
    return true;
}

void render(BelaContext *context, void *)
{
    if (!playbackStarted.load(std::memory_order_acquire)) {
        for (unsigned int frame = 0; frame < context->audioFrames; ++frame) {
            audioWrite(context, frame, 0, 0.0f);
            audioWrite(context, frame, 1, 0.0f);
        }
        return;
    }
    for (size_t i = 0; i < controlCount; ++i) {
        const uint32_t revision =
            controls[i].revision.load(std::memory_order_acquire);
        if (revision != controls[i].appliedRevision) {
            dclang2c_set_float(
                static_cast<unsigned int>(controls[i].index),
                bitsToFloat(controls[i].bits.load(std::memory_order_relaxed)));
            controls[i].appliedRevision = revision;
        }
    }
    dclang2c_render(block.data(), context->audioFrames);
    for (unsigned int frame = 0; frame < context->audioFrames; ++frame) {
        audioWrite(context, frame, 0, block[2 * frame]);
        audioWrite(context, frame, 1, block[2 * frame + 1]);
    }
}

void cleanup(BelaContext *, void *)
{
    receiverRunning.store(false, std::memory_order_release);
    if (receiverSocket >= 0) {
        shutdown(receiverSocket, SHUT_RDWR);
        pthread_join(receiverThread, nullptr);
        close(receiverSocket);
        receiverSocket = -1;
    }
}
