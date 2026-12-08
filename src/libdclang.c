/* dclang, an RPN programming language.

'True refinement seeks simplicity.' - Bruce Lee

Born on 2018-05-05 */

#include "dclang.h"
#include "dclang_dsp.h"
#include "token.c"

// BEGIN HELPERS

static void dclang_print_float(FILE *stream, DCLANG_FLT value, int trailing_space) {
    char buffer[64];
    snprintf(buffer, sizeof buffer, "%0.19g", (double)value);
    fputs(buffer, stream);
    if (isfinite(value) && strchr(buffer, '.') == NULL &&
        strchr(buffer, 'e') == NULL && strchr(buffer, 'E') == NULL)
        fputs(".0", stream);
    if (trailing_space)
        fputc(' ', stream);
}

static int dclang_number_finished(const char *start, char *end) {
    if (end == start)
        return 0;
    while (isspace((unsigned char)*end))
        ++end;
    return *end == '\0';
}

static int dclang_parse_number(const char *token, DCLANG_CELL *number) {
    char *end = NULL;
    while (isspace((unsigned char)*token))
        ++token;
    const char *unsigned_token =
        token[0] == '-' || token[0] == '+' ? token + 1 : token;
    int is_float = strchr(token, '.') != NULL ||
        (strncasecmp(unsigned_token, "0x", 2) != 0 &&
         strpbrk(token, "eE") != NULL);

    errno = 0;
    if (is_float) {
        DCLANG_FLT floating =
#if UINTPTR_MAX == UINT64_MAX
            strtod(token, &end);
#else
            strtof(token, &end);
#endif
        if (!dclang_number_finished(token, end) || errno == ERANGE)
            return 0;
        *number = dclang_float_to_cell(floating);
        return 1;
    }
    if (token[0] == '-') {
        intmax_t integer = strtoimax(token, &end, 0);
        if (!dclang_number_finished(token, end) || errno == ERANGE ||
            integer < INTPTR_MIN || integer > INTPTR_MAX)
            return 0;
        *number = (DCLANG_CELL)(intptr_t)integer;
        return 1;
    }

    uintmax_t integer = strtoumax(token, &end, 0);
    if (!dclang_number_finished(token, end) || errno == ERANGE ||
        integer > UINTPTR_MAX)
        return 0;
    *number = (DCLANG_CELL)integer;
    return 1;
}

static void dclang_midi_report_write_error(PmError error) {
    char host_error[PM_HOST_ERROR_MSG_LEN] = "";
    if (error == pmHostError)
        Pm_GetHostErrorText(host_error, sizeof(host_error));

    fprintf(stderr, "MIDI write failed: %s (%d)%s%s\n",
            Pm_GetErrorText(error), error,
            host_error[0] ? ": " : "", host_error);
}

static int dclang_midi_initialize(void) {
    if (!midi_initialized) {
        midi_initialize_status = Pm_Initialize();
        midi_initialized = 1;
        if (midi_initialize_status < 0) {
            fprintf(stderr, "PortMidi initialization failed: %s (%d)\n",
                    Pm_GetErrorText(midi_initialize_status),
                    midi_initialize_status);
        }
    }
    return midi_initialize_status == pmNoError;
}

// Input pointer handling

void setinput(FILE *fp) {
    file_stack[fsp++] = ifp;
    ifp = fp;
}

void revertinput() {
    if (fsp == 0) {
        exit(0);
    }
    ifp = file_stack[--fsp];
}

////////////////////////////
// Dealing with importing //
////////////////////////////
char *imports[128];
char **import_pnt;
DCLANG_LONG dclang_import(char *infilestr) {
    // check if we've imported already:
    import_pnt = imports;
    while (*import_pnt != NULL) {
        if (strcmp(infilestr, *import_pnt) == 0) {
            return 0;
        } else {
            import_pnt++;
        }
    }
    // we now know it's a new import, register it
    *import_pnt = infilestr;
    // continue with the rest of import process
    DCLANG_INT saved_live_repl = live_repl;
    live_repl = 0;
    char *prefix = getenv("DCLANG_LIBS");
    if (prefix == NULL) {
        printf("DCLANG_LIBS env variable is unset!\n");
        return -1;
    }
    // check existence of file:
    if (access(infilestr, F_OK) == 0) {
        FILE *infile;
        infile = fopen(infilestr, "r");
        setinput(infile);
        repl();
        fclose(infile);
        live_repl = saved_live_repl;
        return 0;
    }
    char full_path[512];
    memset(full_path, 0, 512);
    char *slash = "/";
    strcat(full_path, prefix);
    strcat(full_path, slash);
    strcat(full_path, infilestr);
    if (access(full_path, F_OK) == 0) {
        FILE *infile = fopen(full_path, "r");
        setinput(infile);
        repl();
        fclose(infile);
        live_repl = saved_live_repl;
        return 0;
    }
    printf(
        "The file named %s doesn't appear to exist in the current " \
        "directory, or under %s as %s, or cannot be accessed.\n"
        "You may want to check its existence and permissions!\n",
        infilestr, prefix, full_path
    );
    return -1;
}

DCLANG_CELL dclang_pop() {
// special case -- has a return value b/c it can
// be used in other calls to give a value, which
// also means it can be an API call.
    return data_stack[--data_stack_ptr];
}

// helper functions for sorting

int compare_cells (const void *a, const void *b) {
    intptr_t ia = (intptr_t)*(const DCLANG_CELL *)a;
    intptr_t ib = (intptr_t)*(const DCLANG_CELL *)b;
    return (ia > ib) - (ia < ib);
}

int compare_float_cells(const void *a, const void *b) {
    DCLANG_FLT fa = dclang_cell_to_float(*(const DCLANG_CELL *)a);
    DCLANG_FLT fb = dclang_cell_to_float(*(const DCLANG_CELL *)b);
    if (isnan(fa))
        return isnan(fb) ? 0 : 1;
    if (isnan(fb))
        return -1;
    return (fa > fb) - (fa < fb);
}

int compare_strings (const void *a, const void *b) {
    const char *sa = (const char *) *(const DCLANG_CELL *)a;
    const char *sb = (const char *) *(const DCLANG_CELL *)b;
    return strcmp(sa, sb);
}

// end helper functions for sorting

// helper functions for trees

struct tree_entry *
make_tree_entry(char *key, DCLANG_CELL value) {
    struct tree_entry *new_tree =
        (struct tree_entry *) dclang_malloc(sizeof(struct tree_entry));
    if(!new_tree) {
        printf("make_tree_entry malloc fail\n");
        exit(1);
    }
    new_tree->key = dclang_strdup(key);
    new_tree->value = value;
    return new_tree;
}

int tree_compare_func(const void *l, const void *r) {
    if (l == NULL || r == NULL) return 0;
    struct tree_entry *tree_l = (struct tree_entry *)l;
    struct tree_entry *tree_r = (struct tree_entry *)r;
    return strcmp(tree_l->key, tree_r->key);
}

// helper used by `treewalk`
void print_node(const void *node, const VISIT order, const int depth) {
    if (order == preorder || order == leaf ) {
		    printf(
		        "key=%s, value=%s\n",
		        (*(struct tree_entry **)node)->key,
		        (char *)(DCLANG_PTR)((*(struct tree_entry **)node)->value)
		    );
    }
}

// end helper functions for trees

///////////////////////////////////////////
// Helpers for local variable processing //
///////////////////////////////////////////
// Function to swap two cells
void swap(DCLANG_PTR *a, DCLANG_PTR *b) {
    DCLANG_PTR temp = *a;
    *a = *b;
    *b = temp;
}

// function to reverse an array
void reverse_array(DCLANG_PTR arr[], int n) {
    // Initialize left to the beginning and right to the end
    int left = 0, right = n;
    // Iterate till left is less than right
    while (left < right) {
        // Swap the elements at left and right position
        swap(&arr[left], &arr[right]);
        // Increment the left pointer
        left++;
        // Decrement the right pointer
        right--;
    }
}
// end locals helpers

// audio helpers

#define AUDIO_OUTBUF_SIZE 2048  // 256 frames * 4 bytes * 2 channels

static unsigned char audio_outbuf[AUDIO_OUTBUF_SIZE];
static size_t audio_outbuf_pos = 0;
static int audio_flush_registered = 0;

static void audio_flush(void)
{
    if (audio_outbuf_pos > 0) {
        fwrite(audio_outbuf, 1, audio_outbuf_pos, ofp);
        audio_outbuf_pos = 0;
    }
}

static inline void audio_write_s32le(int32_t sample)
{
    if (audio_outbuf_pos + 4 > AUDIO_OUTBUF_SIZE) {
        audio_flush();
    }

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(audio_outbuf + audio_outbuf_pos, &sample, 4);
    audio_outbuf_pos += 4;
#else
    uint32_t v = (uint32_t)sample;
    audio_outbuf[audio_outbuf_pos++] = (unsigned char)( v        & 0xff);
    audio_outbuf[audio_outbuf_pos++] = (unsigned char)((v >>  8) & 0xff);
    audio_outbuf[audio_outbuf_pos++] = (unsigned char)((v >> 16) & 0xff);
    audio_outbuf[audio_outbuf_pos++] = (unsigned char)((v >> 24) & 0xff);
#endif
}

static inline void audio_write_stereo_s32le(int32_t l, int32_t r)
{
    if (audio_outbuf_pos + 8 > AUDIO_OUTBUF_SIZE) {
        audio_flush();
    }

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(audio_outbuf + audio_outbuf_pos, &l, 4);
    memcpy(audio_outbuf + audio_outbuf_pos + 4, &r, 4);
    audio_outbuf_pos += 8;
#else
    audio_write_s32le(l);
    audio_write_s32le(r);
#endif
}

#define AUDIO_INBUF_SIZE 2048  // 256 frames * 4 bytes * 2 channels

static unsigned char audio_inbuf[AUDIO_INBUF_SIZE];
static size_t audio_inbuf_pos = 0;
static size_t audio_inbuf_len = 0;

static int audio_fill_input(void)
{
    audio_inbuf_len = fread(audio_inbuf, 1, AUDIO_INBUF_SIZE, stdin);
    audio_inbuf_pos = 0;
    return audio_inbuf_len > 0;
}

static inline int audio_read_s32le(int32_t *sample)
{
    if (audio_inbuf_pos + 4 > audio_inbuf_len) {
        if (!audio_fill_input()) {
            return 0;
        }
    }

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(sample, audio_inbuf + audio_inbuf_pos, 4);
#else
    uint32_t v =
        ((uint32_t)audio_inbuf[audio_inbuf_pos]) |
        ((uint32_t)audio_inbuf[audio_inbuf_pos + 1] << 8) |
        ((uint32_t)audio_inbuf[audio_inbuf_pos + 2] << 16) |
        ((uint32_t)audio_inbuf[audio_inbuf_pos + 3] << 24);
    *sample = (int32_t)v;
#endif

    audio_inbuf_pos += 4;
    return 1;
}

static inline int audio_read_stereo_s32le(int32_t *l, int32_t *r)
{
    if (audio_inbuf_pos + 8 > audio_inbuf_len) {
        if (!audio_fill_input()) {
            return 0;
        }
    }

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    memcpy(l, audio_inbuf + audio_inbuf_pos, 4);
    memcpy(r, audio_inbuf + audio_inbuf_pos + 4, 4);
    audio_inbuf_pos += 8;
#else
    if (!audio_read_s32le(l)) return 0;
    if (!audio_read_s32le(r)) return 0;
#endif

    return 1;
}

// end audio helpers

// sqlite3 API helper
static int __sqlcallback(void *NotUsed, int argc, char **argv, char **azColName) {
    int i;
    for(i=0; i<argc; i++){
      printf("%s = %s\n", azColName[i], argv[i] ? argv[i] : "NULL");
    }
    printf("\n");
    return 0;
}

// OSC read helper

/* Validate a field within a received OSC packet.
 * offset and size must fit inside packet_len.
 */
static inline int osc_field_ok(
    DCLANG_LONG packet_len,
    DCLANG_LONG offset,
    DCLANG_LONG size
) {
    return packet_len >= 0 &&
           offset >= 0 &&
           size >= 0 &&
           offset <= packet_len &&
           size <= packet_len - offset &&
           (offset & 3) == 0;
}

// END HELPERS

void dclang_execute() {
    char *char_ptr, *env_key, *env_val, *key, *search_key, *str, *str1, *str2, *buf, *mode, *path, *host, *sql;
    char *oscstr;
    unsigned char *oscbuf;
    regex_t *regex;
    struct tree_entry *te, *te_del, *retval;
    struct Node *list, *next, *node_to_remove, *tail_node, *node, *new_node, *node_before;
    struct hostent *server;
    sqlite3 *db;
    sqlite3_stmt *stmt;
    void *hvalue, *confirm;
    FILE *file;
    DCLANG_INT arrsize, precision, width, bufsize, i, ch, regex_flags, fd, sockfd, portno, rc, osclen, oscval_i;
    DCLANG_CELL value, val, val1, val2, tree_val;
    DCLANG_FLT a, b, c, oscval_f;
    DCLANG_LONG slot, truth, result, midi_status, midi_data1, midi_data2;
    DCLANG_PTR arrstart, env_key_addr, key_addr, idx, offset, next_var, size, tree_idx, \
               list_ptr, str_ptr_addr, str_ptr_addr2, dest, delim, buflen, strpt, bufaddr, num_bytes;
    DCLANG_ULONG shift_amt, base, fmt;

    static void *dispatch_table[] = {
        &&OP_NOOP,
        &&OP_PUSH,
        &&OP_PUSH_NO_CHECK,
        &&OP_DROP,
        &&OP_DUP,
        &&OP_OVER,
        &&OP_PICK,
        &&OP_SWAP,
        &&OP_DROP2,
        &&OP_DUP2,
        &&OP_OVER2,
        &&OP_DEPTH,
        &&OP_CLEAR,
        &&OP_INC,
        &&OP_SINC,
        &&OP_SINCN,
        &&OP_SSETN,
        &&OP_SVPUSH,
        &&OP_SVPOP,
        &&OP_SVDROP,
        &&OP_SVPICK,
        &&OP_SVDEPTH,
        &&OP_SVCLEAR,
        &&OP_SHOW,
        &&OP_SHOWUNSIGNED,
        &&OP_SHOWFLOAT,
        &&OP_SHOWNOSPACE,
        &&OP_SHOWUNSIGNEDNOSPACE,
        &&OP_SHOWFLOATNOSPACE,
        &&OP_SHOWINTRJ,
        &&OP_SHOWUNSIGNEDRJ,
        &&OP_SHOWRJ,
        &&OP_SHOWPZ,
        &&OP_SHOWSTACK,
        &&OP_NULL,
        &&OP_FALSE,
        &&OP_TRUE,
        &&OP_EQ,
        &&OP_NOTEQ,
        &&OP_LT,
        &&OP_GT,
        &&OP_LTE,
        &&OP_GTE,
        &&OP_FEQ,
        &&OP_FNOTEQ,
        &&OP_FLT,
        &&OP_FGT,
        &&OP_FLTE,
        &&OP_FGTE,
        &&OP_ASSERT,
        &&OP_AND,
        &&OP_OR,
        &&OP_XOR,
        &&OP_NOT,
        &&OP_LSHIFT,
        &&OP_RSHIFT,
        &&OP_ADD,
        &&OP_SUB,
        &&OP_MUL,
        &&OP_MULDIV,
        &&OP_MULDIVMOD,
        &&OP_DIV,
        &&OP_MOD,
        &&OP_DIVMOD,
        &&OP_ABS,
        &&OP_MIN,
        &&OP_MAX,
        &&OP_FADD,
        &&OP_FSUB,
        &&OP_FMUL,
        &&OP_FDIV,
        &&OP_FMOD,
        &&OP_FABS,
        &&OP_FMIN,
        &&OP_FMAX,
        &&OP_ROUND,
        &&OP_CEIL,
        &&OP_FLOOR,
        &&OP_ITOF,
        &&OP_FTOI,
        &&OP_POWER,
        &&OP_SQRT,
        &&OP_EXP,
        &&OP_LOG,
        &&OP_LOG2,
        &&OP_LOG10,
        &&OP_E,
        &&OP_PI,
        &&OP_SINE,
        &&OP_COS,
        &&OP_TAN,
        &&OP_ASINE,
        &&OP_ACOS,
        &&OP_ATAN,
        &&OP_ATAN2,
        &&OP_SINH,
        &&OP_COSH,
        &&OP_TANH,
        &&OP_RAND,
        &&OP_VARIABLE,
        &&OP_PEEK,
        &&OP_PEEKOFFSET,
        &&OP_POKE,
        &&OP_POKE_INC,
        &&OP_POKEOFFSET_INC,
        &&OP_POKEOFFSET_INCN,
        &&OP_POKEOFFSET_SETN,
        &&OP_ALLOT,
        &&OP_CREATE,
        &&OP_COMMA,
        &&OP_HERE,
        &&OP_CONSTANT,
        &&OP_ENVSET,
        &&OP_ENVGET,
        &&OP_SORTNUMS,
        &&OP_SORTFLOATS,
        &&OP_SORTSTRS,
        &&OP_HASHSET,
        &&OP_HASHGET,
        &&OP_HASHKEYS,
        &&OP_TREEMAKE,
        &&OP_TREESET,
        &&OP_TREEGET,
        &&OP_TREEWALK,
        &&OP_TREEDELETE,
        &&OP_TREEDESTROY,
        &&OP_LISTMAKE,
        &&OP_LISTNEXT,
        &&OP_LISTSET,
        &&OP_LISTGET,
        &&OP_LISTPUSH,
        &&OP_LISTPOP,
        &&OP_LISTINSERT,
        &&OP_LISTREMOVE,
        &&OP_LISTSIZE,
        &&OP_LISTDELETE,
        &&OP_TIMES,
        &&OP_AGAIN,
        &&OP_EXITTIMES,
        &&OP_FOR,
        &&OP_NEXT,
        &&OP_EXITFOR,
        &&OP_I,
        &&OP_J,
        &&OP_K,
        &&OP_JUMPZ,
        &&OP_JUMPU,
        &&OP_IF,
        &&OP_ELSE,
        &&OP_ENDIF,
        &&OP_CALL,
        &&OP_SET_LOCAL,
        &&OP_GET_LOCAL,
        &&OP_RETURN,
        &&OP_CLOCK,
        &&OP_MONOCLOCK,
        &&_OP_CLOCK_ADD,
        &&_OP_CLOCK_MOD,
        &&_OP_SLEEP_UNTIL,
        &&OP_EPOCH,
        &&OP_EPOCH_TO_DT,
        &&OP_DT_TO_EPOCH,
        &&OP_SLEEP,
        &&OP_CR,
        &&OP_PRINT,
        &&OP_EMIT,
        &&OP_UEMIT,
        &&OP_STEREO_OUT32,
        &&OP_STEREO_IN32,
        &&OP_ISALNUM,
        &&OP_ISALPHA,
        &&OP_ISCNTRL,
        &&OP_ISDIGIT,
        &&OP_ISGRAPH,
        &&OP_ISLOWER,
        &&OP_ISPRINT,
        &&OP_ISPUNCT,
        &&OP_ISSPACE,
        &&OP_ISUPPER,
        &&OP_ISXDIGIT,
        &&OP_TOHEX,
        &&OP_TOSTR,
        &&OP_TONUM,
        &&OP_ORD,
        &&OP_TOLOWER,
        &&OP_TOUPPER,
        &&OP_STRLEN,
        &&OP_STREQ,
        &&OP_STRLT,
        &&OP_STRGT,
        &&OP_STRFIND,
        &&OP_STRSPN,
        &&OP_STRCSPN,
        &&OP_STRTOK,
        &&OP_MEMPCPY,
        &&OP_MEMSET,
        &&OP_MKBUF,
        &&OP_FREE,
        &&OP_MARK,
        &&OP_REWIND,
        &&OP_MEMUSED,
        &&OP_IMPORT,
        &&OP_FILEOPEN,
        &&OP_FILEMEMOPEN,
        &&OP_FILEREAD,
        &&OP_FILEREADLINE,
        &&OP_FILEREADALL,
        &&OP_FILESEEK,
        &&OP_FILETELL,
        &&OP_FILEWRITE,
        &&OP_FILEFLUSH,
        &&OP_FILECLOSE,
        &&OP_REDIRECT,
        &&OP_SETERR,
        &&OP_SETOUT,
        &&OP_FLUSH,
        &&OP_OPEN,
        &&OP_READ,
        &&OP_WRITE,
        &&OP_CLOSE,
        &&OP_TCPLISTEN,
        &&OP_TCPACCEPT,
        &&OP_TCPCONNECT,
        &&OP_UDPSOCKET,
        &&OP_UDPBIND,
        &&OP_UDPBIND_ANY,
        &&OP_UDPCONNECT,
        &&OP_UDPSEND,
        &&OP_UDPRECV,
        &&OP_UDPCLOSE,
        &&OP_BLOCKSIGINT,
        &&OP_UNBLOCKSIGINT,
        &&OP_FORK,
        &&OP_EXIT,
        &&OP_SHOWPRIMITIVES,
        &&OP_SHOWWORDS,
        &&OP_SHOWCONSTS,
        &&OP_SHOWVARS,
        &&OP_EXEC,
        &&OP_INPUT,
        &&_OP_REGCOMP,
        &&_OP_REGEXEC,
        &&_OP_REGREAD,
        &&_OP_SQLITEOPEN,
        &&_OP_SQLITEPREPARE,
        &&_OP_SQLITESTEP,
        &&_OP_SQLITECOLUMN,
        &&_OP_SQLITEFINALIZE,
        &&_OP_SQLITEEXEC,
        &&_OP_SQLITECLOSE,
        &&_OP_PM_LIST,
        &&_OP_PM_OPENOUT,
        &&_OP_PM_WS,
        &&_OP_PM_WSR,
        &&_OP_PM_OPENIN,
        &&_OP_PM_READ,
        &&_OP_PM_CLOSE,
        &&_OP_PM_TERMINATE,
        &&_OP_OSC_PUT_STR,
        &&_OP_OSC_PUT_I32,
        &&_OP_OSC_PUT_F32,
        &&_OP_OSC_GET_STR,
        &&_OP_OSC_GET_I32,
        &&_OP_OSC_GET_F32,
        &&_OP_DSP_PHASOR,
        &&_OP_DSP_DELAY,
        &&_OP_DSP_REVERB,
        &&_OP_DSP_FM,
        &&_OP_DSP_SINELOOP,
        &&_OP_DSP_TRI,
        &&_OP_DSP_SAWTOOTH,
        &&_OP_DSP_WAVETABLE,
        &&_OP_DSP_PORT,
        &&_OP_DSP_FAST_SIN,
        &&_OP_DSP_FAST_TANH,
        &&_OP_DSP_REVERB_CELLS
    };
    while (1) {
        goto *dispatch_table[prog[iptr].opcode];

        OP_NOOP:
            return;
        _OP_DSP_PHASOR: {
            if (data_stack_ptr < 4) {
                return;
            }
            DCLANG_FLT count = (DCLANG_FLT)POP;
            DCLANG_FLT base = (DCLANG_FLT)POP;
            DCLANG_FLT sample_rate = dclang_cell_to_float(POP);
            DCLANG_FLT hz = dclang_cell_to_float(POP);
            uint32_t old_phase;
            if (!dclang_phase_step(vars, NUMVARS, hz, sample_rate, base, count, &old_phase)) {
                fprintf(stderr, "_phasor -- invalid DSP state (hz=%g, sample_rate=%g, base=%g, count=%g)\n",
                        (double)hz, (double)sample_rate, (double)base, (double)count);
                return;
            }
            push(dclang_float_to_cell((DCLANG_FLT)dclang_phase_unit(old_phase)));
            NEXT;
        }
        _OP_DSP_DELAY: {
            if (data_stack_ptr < 2) {
                return;
            }
            DCLANG_FLT distance = dclang_cell_to_float(POP);
            DCLANG_FLT base = (DCLANG_FLT)POP;
            DCLANG_FLT sample;
            if (!dclang_delay_sample(vars, NUMVARS, base, distance, &sample)) {
                fprintf(stderr, "_delay -- invalid DSP state (base=%g, distance=%g)\n",
                        (double)base, (double)distance);
                return;
            }
            push(dclang_float_to_cell(sample));
            NEXT;
        }
        _OP_DSP_REVERB: {
            if (data_stack_ptr < 6) {
                return;
            }
            DCLANG_FLT sample_rate = dclang_cell_to_float(POP);
            DCLANG_FLT feedback = dclang_cell_to_float(POP);
            DCLANG_FLT cutoff = dclang_cell_to_float(POP);
            DCLANG_FLT base_arg = (DCLANG_FLT)POP;
            DCLANG_FLT right = dclang_cell_to_float(POP);
            DCLANG_FLT left = dclang_cell_to_float(POP);
            double wet_left, wet_right;
            if (!dclang_reverb_sample(vars, NUMVARS, left, right, base_arg, cutoff,
                                      feedback, sample_rate, &wet_left, &wet_right)) {
                fprintf(stderr, "_reverb -- invalid DSP state (base=%g, cutoff=%g, feedback=%g, sample_rate=%g)\n",
                        base_arg, cutoff, feedback, sample_rate);
                return;
            }
            push(dclang_float_to_cell(wet_left));
            push(dclang_float_to_cell(wet_right));
            NEXT;
        }
        _OP_DSP_FM: {
            if (data_stack_ptr < 8)
                return;
            double count = (double)POP;
            double base = (double)POP;
            double table_length = (double)POP;
            double table = (double)POP;
            double sample_rate = dclang_cell_to_float(POP);
            double index = dclang_cell_to_float(POP);
            double modulator_hz = dclang_cell_to_float(POP);
            double carrier_hz = dclang_cell_to_float(POP);
            double sample;
            if (!dclang_fm_sample(vars, NUMVARS, carrier_hz, modulator_hz, index,
                                  sample_rate, table, table_length, base, count, &sample)) {
                fprintf(stderr, "_fm -- invalid DSP state\n");
                return;
            }
            push(dclang_float_to_cell(sample));
            NEXT;
        }
        _OP_DSP_SINELOOP: {
            if (data_stack_ptr < 8)
                return;
            double count = (double)POP;
            double base = (double)POP;
            double table_length = (double)POP;
            double table = (double)POP;
            double sample_rate = dclang_cell_to_float(POP);
            double feedback = dclang_cell_to_float(POP);
            double hz = dclang_cell_to_float(POP);
            double address = (double)POP;
            double sample;
            if (!dclang_sineloop_sample(vars, NUMVARS, address, hz, feedback,
                                        sample_rate, table, table_length, base, count, &sample)) {
                fprintf(stderr, "_sineloop -- invalid DSP state\n");
                return;
            }
            push(dclang_float_to_cell(sample));
            NEXT;
        }
        _OP_DSP_TRI: {
            if (data_stack_ptr < 4)
                return;
            double count = (double)POP;
            double base = (double)POP;
            double sample_rate = dclang_cell_to_float(POP);
            double hz = dclang_cell_to_float(POP);
            double sample;
            if (!dclang_tri_sample(vars, NUMVARS, hz, sample_rate, base, count, &sample))
            {
                fprintf(stderr, "_tri -- invalid DSP state (step=%g, base=%g, count=%g)\n",
                        hz, base, count);
                return;
            }
            push(dclang_float_to_cell(sample));
            NEXT;
        }
        _OP_DSP_SAWTOOTH: {
            if (data_stack_ptr < 4)
                return;
            double count = (double)POP;
            double base = (double)POP;
            double sample_rate = dclang_cell_to_float(POP);
            double hz = dclang_cell_to_float(POP);
            double sample;
            if (!dclang_sawtooth_sample(vars, NUMVARS, hz, sample_rate, base, count, &sample))
            {
                fprintf(stderr, "_sawtooth -- invalid DSP state (step=%g, base=%g, count=%g)\n",
                        hz, base, count);
                return;
            }
            push(dclang_float_to_cell(sample));
            NEXT;
        }
        _OP_DSP_WAVETABLE: {
            if (data_stack_ptr < 7)
                return;
            double count = (double)POP;
            double base = (double)POP;
            double table_length = (double)POP;
            double table = (double)POP;
            double sample_rate = dclang_cell_to_float(POP);
            double phase_offset = dclang_cell_to_float(POP);
            double hz = dclang_cell_to_float(POP);
            double sample;
            if (!dclang_wavetable_sample(vars, NUMVARS, hz, phase_offset, sample_rate, table,
                                         table_length, base, count, &sample)) {
                fprintf(stderr, "_wavetable -- invalid DSP state\n");
                return;
            }
            push(dclang_float_to_cell(sample));
            NEXT;
        }
        _OP_DSP_PORT: {
            if (data_stack_ptr < 4)
                return;
            double fall = dclang_cell_to_float(POP);
            double rise = dclang_cell_to_float(POP);
            double address = (double)POP;
            double signal = dclang_cell_to_float(POP);
            double sample;
            if (!dclang_port_sample(vars, NUMVARS, signal, address, rise, fall, &sample))
            {
                fprintf(stderr, "_port -- invalid DSP state (signal=%g, memory=%g, rise=%g, fall=%g)\n",
                        signal, address, rise, fall);
                return;
            }
            push(dclang_float_to_cell(sample));
            NEXT;
        }
        _OP_DSP_FAST_SIN:
            if (data_stack_ptr < 1)
                return;
            push(dclang_float_to_cell(dclang_fast_sin(dclang_cell_to_float(POP))));
            NEXT;
        _OP_DSP_FAST_TANH:
            if (data_stack_ptr < 1)
                return;
            push(dclang_float_to_cell(dclang_fast_tanh(dclang_cell_to_float(POP))));
            NEXT;
        _OP_DSP_REVERB_CELLS:
#ifdef DCLANG_REVERB_CELL_COUNT
            push((DCLANG_CELL)DCLANG_REVERB_CELL_COUNT);
#else
            push((DCLANG_CELL)DCLANG_PHIVERB_CELLS);
#endif
            NEXT;
        // stack ops
        OP_PUSH:
            if (data_stack_ptr >= DATA_STACK_SIZE) {
                printf("push -- stack overflow!\n");
                data_stack_ptr = 0;
            }
            data_stack[data_stack_ptr++] = prog[iptr].param;
            NEXT;
        OP_PUSH_NO_CHECK:
            data_stack[data_stack_ptr++] = prog[iptr].param;
            NEXT;
        OP_DROP:
            if (data_stack_ptr < 1) {
                printf("drop -- stack underflow!\n");
                return;
            }
            --data_stack_ptr;
            NEXT;
        OP_DUP:
            if (data_stack_ptr < 1) {
                printf("dup -- stack underflow!\n");
                return;
            }
            push(data_stack[data_stack_ptr - 1]);
            NEXT;
        OP_OVER:
            if (data_stack_ptr < 2) {
                printf("over -- stack underflow!\n");
                return;
            }
            push(data_stack[data_stack_ptr - 2]);
            NEXT;
        OP_PICK:
            if (data_stack_ptr < 1) {
                 printf("pick -- stack underflow!\n");
                 return;
            }
            DCLANG_PTR pick_idx = (DCLANG_PTR)POP;
            if (data_stack_ptr < (pick_idx + 1)) {
                printf("pick -- stack not deep enough!\n");
                return;
            }
            val = data_stack[data_stack_ptr - (pick_idx + 1)];
            data_stack[data_stack_ptr++] = val;
            NEXT;
        OP_SWAP:
            if (data_stack_ptr < 2) {
                printf("swap -- stack underflow!\n");
                return;
            }
            val1 = data_stack[--data_stack_ptr];
            val2 = data_stack[--data_stack_ptr];
            data_stack[data_stack_ptr++] = val1;
            data_stack[data_stack_ptr++] = val2;
            NEXT;
        OP_DROP2:
            if (data_stack_ptr < 2) {
                printf("2drop -- stack underflow!\n");
                return;
            }
            --data_stack_ptr;
            --data_stack_ptr;
            NEXT;
        OP_DUP2:
            if (data_stack_ptr < 2) {
                printf("2dup -- stack underflow!\n");
                return;
            }
            val2 = data_stack[data_stack_ptr - 1];
            push(data_stack[data_stack_ptr - 2]);
            push(data_stack[data_stack_ptr - 2]);
            NEXT;
        OP_OVER2:
            if (data_stack_ptr < 4) {
                printf("2over -- stack underflow!\n");
                return;
            }
            push(data_stack[data_stack_ptr - 4]);
            push(data_stack[data_stack_ptr - 4]);
            NEXT;
        OP_DEPTH:
            size = data_stack_ptr;
            push((DCLANG_CELL)size);
            NEXT;
        OP_CLEAR:
            // clears the stack!
            data_stack_ptr = 0;
            NEXT;
        OP_INC:
            if (data_stack_ptr < 1) {
                 printf("inc -- stack underflow!\n");
                 return;
            }
            data_stack[data_stack_ptr - 1] += 1;
            NEXT;
        OP_SINC:
            if (data_stack_ptr < 1) {
                 printf("sinc -- stack underflow!\n");
                 return;
            }
            DCLANG_PTR sinc_idx = (DCLANG_PTR)POP;
            if (data_stack_ptr < (sinc_idx + 1)) {
                printf("sinc -- stack not deep enough!\n");
                return;
            }
            data_stack[data_stack_ptr - (sinc_idx + 1)] += 1;
            NEXT;
        OP_SINCN:
          if (data_stack_ptr < 2) {
               printf("sincn -- stack underflow!\n");
               return;
          }
          DCLANG_PTR sincn_idx = (DCLANG_PTR)POP;
          DCLANG_CELL sincn_val = POP;
          if (data_stack_ptr < (sincn_idx + 1)) {
              printf("sincn -- stack not deep enough!\n");
              return;
          }
          data_stack[data_stack_ptr - (sincn_idx + 1)] += sincn_val;
          NEXT;
        OP_SSETN:
            if (data_stack_ptr < 2) {
                 printf("ssetn -- stack underflow!\n");
                 return;
            }
            DCLANG_PTR ssetn_idx = (DCLANG_PTR)POP;
            DCLANG_CELL ssetn_val = POP;
            if (data_stack_ptr < (ssetn_idx + 1)) {
                printf("ssetn -- stack not deep enough!\n");
                return;
            }
            data_stack[data_stack_ptr - (ssetn_idx + 1)] = ssetn_val;
            NEXT;
        // save-stack ops
        OP_SVPUSH:
            if (save_data_stack_ptr >= DATA_STACK_SIZE) {
                printf("svpush -- stack overflow!\n");
                save_data_stack_ptr = 0;
            }
            val = POP;
            data_stack[save_data_stack_ptr++ + DATA_STACK_SIZE] = val;
            NEXT;
        OP_SVPOP:
            if (save_data_stack_ptr <= 0) {
                printf("svdrop -- stack underflow!\n");
                save_data_stack_ptr = 0;
                return;
            }
            val = data_stack[--save_data_stack_ptr + DATA_STACK_SIZE];
            data_stack[data_stack_ptr++] = val;
            NEXT;
        OP_SVDROP:
            if (save_data_stack_ptr <= 0) {
                printf("svdrop -- stack underflow!\n");
                return;
            }
            --save_data_stack_ptr;
            NEXT;
        OP_SVPICK:
            if (save_data_stack_ptr <= 0) {
                 printf("svpick -- stack underflow!\n");
                 return;
            }
            DCLANG_PTR svpick_idx = (DCLANG_PTR)POP;
            if (save_data_stack_ptr < (svpick_idx + 1)) {
                printf("svpick -- stack not deep enough!\n");
                return;
            }
            val = data_stack[(save_data_stack_ptr - (svpick_idx + 1)) + DATA_STACK_SIZE];
            data_stack[data_stack_ptr++] = val;
            NEXT;
        OP_SVDEPTH:
            size = save_data_stack_ptr;
            data_stack[data_stack_ptr++] = (DCLANG_CELL)size;
            NEXT;
        OP_SVCLEAR:
            // clears the stack!
            save_data_stack_ptr = 0;
            NEXT;
        // stack display primitives
        OP_SHOW:
            if (data_stack_ptr < 1) {
                printf(". -- stack underflow; needs <value>\n");
                return;
            }
            fprintf(ofp, "%" PRIdPTR " ",
                    (intptr_t)data_stack[--data_stack_ptr]);
            fflush(ofp);
            NEXT;
        OP_SHOWUNSIGNED:
            if (data_stack_ptr < 1) {
                printf("u. -- stack underflow; needs <value>\n");
                return;
            }
            fprintf(ofp, "%" PRIuPTR " ", data_stack[--data_stack_ptr]);
            fflush(ofp);
            NEXT;
        OP_SHOWFLOAT:
            if (data_stack_ptr < 1) {
                printf("f. -- stack underflow; needs <float>\n");
                return;
            }
            dclang_print_float(ofp,
                               dclang_cell_to_float(data_stack[--data_stack_ptr]),
                               1);
            fflush(ofp);
            NEXT;
        OP_SHOWNOSPACE:
            if (data_stack_ptr < 1) {
                printf(".. -- stack underflow; needs <value>\n");
                return;
            }
            fprintf(ofp, "%" PRIdPTR, (intptr_t)data_stack[--data_stack_ptr]);
            fflush(ofp);
            NEXT;
        OP_SHOWUNSIGNEDNOSPACE:
            if (data_stack_ptr < 1) {
                printf("u.. -- stack underflow; needs <value>\n");
                return;
            }
            fprintf(ofp, "%" PRIuPTR, data_stack[--data_stack_ptr]);
            fflush(ofp);
            NEXT;
        OP_SHOWFLOATNOSPACE:
            if (data_stack_ptr < 1) {
                printf("f.. -- stack underflow; needs <float>\n");
                return;
            }
            dclang_print_float(ofp,
                               dclang_cell_to_float(data_stack[--data_stack_ptr]),
                               0);
            fflush(ofp);
            NEXT;
        OP_SHOWINTRJ:
            if (data_stack_ptr < 2) {
                printf(".rj -- stack underflow; needs <value> <width>\n");
                return;
            }
            width = (DCLANG_LONG)POP;
            fprintf(ofp, "%*" PRIdPTR " ", width, (intptr_t)POP);
            fflush(ofp);
            NEXT;
        OP_SHOWUNSIGNEDRJ:
            if (data_stack_ptr < 2) {
                printf("u.rj -- stack underflow; needs <value> <width>\n");
                return;
            }
            width = (DCLANG_LONG)POP;
            fprintf(ofp, "%*" PRIuPTR " ", width, POP);
            fflush(ofp);
            NEXT;
        OP_SHOWRJ:
            if (data_stack_ptr < 3) {
                printf("f.rj -- stack underflow; needs <value> <width> <precision> on the stack\n");
                return;
            }
            // right-justified for pretty printing!
            precision = (DCLANG_LONG)POP;
            width = (DCLANG_LONG)POP;
            fprintf(ofp, "%*.*f ", width, precision,
                    (double)dclang_cell_to_float(POP));
            fflush(ofp);
            NEXT;
        OP_SHOWPZ:
            // left pad with zeros
            if (data_stack_ptr < 3) {
                printf("f.pz -- stack underflow; needs <value> <width> <precision> on the stack\n");
                return;
            }
            precision = (DCLANG_LONG)POP;
            width = (DCLANG_LONG)POP;
            fprintf(ofp, "%0*.*f ", width, precision,
                    (double)dclang_cell_to_float(POP));
            fflush(ofp);
            NEXT;
        OP_SHOWSTACK: ;
            DCLANG_LONG shx;
            char *joiner;
            shx = data_stack_ptr > 16 ? data_stack_ptr - 16 : 0;
            joiner = shx == 0 ? " " : " ... ";
            fprintf(ofp, "data_stack: <%lu>%s", data_stack_ptr, joiner);
            fflush(ofp);
            for (shx=0; shx < data_stack_ptr; shx++) {
                fprintf(ofp, "0x%0*" PRIxPTR " ",
                        (int)(sizeof(DCLANG_CELL) * 2), data_stack[shx]);
                fflush(ofp);
            }
            fprintf(ofp, "\n");
            // do the save data stack as well:
            DCLANG_LONG shy;
            char *sv_joiner;
            shy = save_data_stack_ptr > 16 ? save_data_stack_ptr - 16 : 0;
            sv_joiner = shy == 0 ? " " : " ... ";
            fprintf(ofp, "save_stack: <%lu>%s", save_data_stack_ptr, sv_joiner);
            fflush(ofp);
            for (shy=0; shy < save_data_stack_ptr; shy++) {
                fprintf(ofp, "0x%0*" PRIxPTR " ",
                        (int)(sizeof(DCLANG_CELL) * 2),
                        data_stack[shy + DATA_STACK_SIZE]);
                fflush(ofp);
            }
            fprintf(ofp, "\n");
            NEXT;
        // true/false syntactic sugar
        OP_NULL: ;
            void *ptr = NULL;
            push((DCLANG_LONG)ptr);
            NEXT;
        OP_FALSE:
            push(0);
            NEXT;
        OP_TRUE:
            push(-1);
            NEXT;
        // comparison booleans
        OP_EQ:
            if (data_stack_ptr < 2)
            {
                printf("= -- stack underflow; needs <val1> <val2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push(val1 == val2 ? UINTPTR_MAX : 0);
            NEXT;
        OP_NOTEQ:
            if (data_stack_ptr < 2)
            {
                printf("<> -- stack underflow; needs <val1> <val2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push(val1 != val2 ? UINTPTR_MAX : 0);
            NEXT;
        OP_GT:
            if (data_stack_ptr < 2)
            {
                printf("> -- stack underflow; needs <val1> <val2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push((intptr_t)val1 > (intptr_t)val2 ? UINTPTR_MAX : 0);
            NEXT;
        OP_LT:
            if (data_stack_ptr < 2)
            {
                printf("< -- stack underflow; needs <val1> <val2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push((intptr_t)val1 < (intptr_t)val2 ? UINTPTR_MAX : 0);
            NEXT;
        OP_GTE:
            if (data_stack_ptr < 2)
            {
                printf(">= -- stack underflow; needs <val1> <val2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push((intptr_t)val1 >= (intptr_t)val2 ? UINTPTR_MAX : 0);
            NEXT;
        OP_LTE:
            if (data_stack_ptr < 2)
            {
                printf("<= -- stack underflow; needs <val1> <val2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push((intptr_t)val1 <= (intptr_t)val2 ? UINTPTR_MAX : 0);
            NEXT;
        OP_FEQ:
            if (data_stack_ptr < 2) { printf("f= -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(a == b ? UINTPTR_MAX : 0);
            NEXT;
        OP_FNOTEQ:
            if (data_stack_ptr < 2) { printf("f<> -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(a != b ? UINTPTR_MAX : 0);
            NEXT;
        OP_FLT:
            if (data_stack_ptr < 2) { printf("f< -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(b < a ? UINTPTR_MAX : 0);
            NEXT;
        OP_FGT:
            if (data_stack_ptr < 2) { printf("f> -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(b > a ? UINTPTR_MAX : 0);
            NEXT;
        OP_FLTE:
            if (data_stack_ptr < 2) { printf("f<= -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(b <= a ? UINTPTR_MAX : 0);
            NEXT;
        OP_FGTE:
            if (data_stack_ptr < 2) { printf("f>= -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(b >= a ? UINTPTR_MAX : 0);
            NEXT;
        // assertions
        OP_ASSERT:
            if (data_stack_ptr < 1)
            {
                printf("assert -- stack underflow; needs <bool> on the stack!\n");
                return;
            }
            truth = POP;
            if (truth == 0) {
                printf("ASSERT FAIL!\n");
            }
            NEXT;
        // bitwise operators
        OP_AND:
            if (data_stack_ptr < 2)
            {
                printf("and -- stack underflow; needs <int1> <int2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push(val1 & val2);
            NEXT;
        OP_OR:
            if (data_stack_ptr < 2)
            {
                printf("or -- stack underflow; needs <int1> <int2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push(val1 | val2);
            NEXT;
        OP_XOR:
            if (data_stack_ptr < 2)
            {
                printf("xor -- stack underflow; needs <int1> <int2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push(val1 ^ val2);
            NEXT;
        OP_NOT:
            if (data_stack_ptr < 1)
            {
                printf("not -- stack underflow; needs <int> on the stack!\n");
                return;
            }
            push(~(DCLANG_LONG)POP);
            NEXT;
        OP_LSHIFT:
            if (data_stack_ptr < 2)
            {
                printf("<< -- stack underflow; needs <int1> <int2> on the stack!\n");
                return;
            }
            shift_amt = (DCLANG_ULONG)POP & (sizeof(DCLANG_CELL) * CHAR_BIT - 1);
            base = (DCLANG_ULONG)POP;
            push((DCLANG_ULONG)base << shift_amt);
            NEXT;
        OP_RSHIFT:
            if (data_stack_ptr < 2)
            {
                printf(">> -- stack underflow; needs <int1> <int2> on the stack!\n");
                return;
            }
            shift_amt = (DCLANG_ULONG)POP & (sizeof(DCLANG_CELL) * CHAR_BIT - 1);
            base = (DCLANG_ULONG)POP;
            push((DCLANG_ULONG)base >> shift_amt);
            NEXT;
        // math
        OP_ADD:
            if (data_stack_ptr < 2)
            {
                printf("+ -- stack underflow; needs <num1> <num2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push(val1 + val2);
            NEXT;
        OP_SUB:
            if (data_stack_ptr < 2)
            {
                printf("- -- stack underflow; needs <num1> <num2> on the stack!\n");
                return;
            }
            DCLANG_CELL subtrahend = POP;
            push(POP - subtrahend);
            NEXT;
        OP_MUL:
            if (data_stack_ptr < 2)
            {
                printf("* -- stack underflow; needs <num1> <num2> on the stack!\n");
                return;
            }
            val2 = POP; val1 = POP;
            push(val1 * val2);
            NEXT;
        OP_MULDIV:
            if (data_stack_ptr < 3)
            {
                printf("*/ -- stack underflow; needs <multiplicand> <multiplier> <divisor>\n");
                return;
            }
            intptr_t muldiv_divisor = (intptr_t)POP;
            intptr_t muldiv_multiplier = (intptr_t)POP;
            intptr_t muldiv_multiplicand = (intptr_t)POP;
            if (muldiv_divisor == 0) {
                printf("*/ -- integer division by zero\n");
                return;
            }
            DCLANG_WIDE_INT muldiv_result =
                ((DCLANG_WIDE_INT)muldiv_multiplicand *
                 (DCLANG_WIDE_INT)muldiv_multiplier) /
                (DCLANG_WIDE_INT)muldiv_divisor;
            if (muldiv_result < (DCLANG_WIDE_INT)INTPTR_MIN ||
                muldiv_result > (DCLANG_WIDE_INT)INTPTR_MAX) {
                printf("*/ -- result outside signed integer range\n");
                return;
            }
            push((DCLANG_CELL)(intptr_t)muldiv_result);
            NEXT;
        OP_MULDIVMOD:
            if (data_stack_ptr < 3)
            {
                printf("*/%% -- stack underflow; needs <multiplicand> <multiplier> <divisor>\n");
                return;
            }
            intptr_t muldivmod_divisor = (intptr_t)POP;
            intptr_t muldivmod_multiplier = (intptr_t)POP;
            intptr_t muldivmod_multiplicand = (intptr_t)POP;
            if (muldivmod_divisor == 0) {
                printf("*/%% -- integer division by zero\n");
                return;
            }
            DCLANG_WIDE_INT muldivmod_product =
                (DCLANG_WIDE_INT)muldivmod_multiplicand *
                (DCLANG_WIDE_INT)muldivmod_multiplier;
            DCLANG_WIDE_INT muldivmod_quotient =
                muldivmod_product / (DCLANG_WIDE_INT)muldivmod_divisor;
            if (muldivmod_quotient < (DCLANG_WIDE_INT)INTPTR_MIN ||
                muldivmod_quotient > (DCLANG_WIDE_INT)INTPTR_MAX) {
                printf("*/%% -- quotient outside signed integer range\n");
                return;
            }
            push((DCLANG_CELL)(intptr_t)muldivmod_quotient);
            push((DCLANG_CELL)(intptr_t)
                 (muldivmod_product % (DCLANG_WIDE_INT)muldivmod_divisor));
            NEXT;
        OP_DIV:
            if (data_stack_ptr < 2)
            {
                printf("/ -- stack underflow; needs <num1> <num2> on the stack!\n");
                return;
            }
            intptr_t divisor = (intptr_t)POP;
            intptr_t division_dividend = (intptr_t)POP;
            if (divisor == 0 || (division_dividend == INTPTR_MIN && divisor == -1)) {
                printf("/ -- invalid integer division\n");
                return;
            }
            push((DCLANG_CELL)(division_dividend / divisor));
            NEXT;
        OP_MOD:
            if (data_stack_ptr < 2)
            {
                printf("%% -- stack underflow; needs <num1> <num2> on the stack!\n");
                return;
            }
            intptr_t modulus = (intptr_t)POP;
            intptr_t modulus_dividend = (intptr_t)POP;
            if (modulus == 0) {
                printf("%% -- integer division by zero\n");
                return;
            }
            push((DCLANG_CELL)(modulus_dividend % modulus));
            NEXT;
        OP_DIVMOD:
            if (data_stack_ptr < 2)
            {
                printf("/%% -- stack underflow; needs <dividend> <divisor>\n");
                return;
            }
            intptr_t divmod_divisor = (intptr_t)POP;
            intptr_t divmod_dividend = (intptr_t)POP;
            if (divmod_divisor == 0 ||
                (divmod_dividend == INTPTR_MIN && divmod_divisor == -1)) {
                printf("/%% -- invalid integer division\n");
                return;
            }
            push((DCLANG_CELL)(divmod_dividend / divmod_divisor));
            push((DCLANG_CELL)(divmod_dividend % divmod_divisor));
            NEXT;
        OP_ABS:
            if (data_stack_ptr < 1)
            {
                printf("abs -- stack underflow; needs <num> on the stack!\n");
                return;
            }
            intptr_t integer = (intptr_t)POP;
            push(integer < 0 ? (DCLANG_CELL)(0 - (DCLANG_CELL)integer)
                             : (DCLANG_CELL)integer);
            NEXT;
        OP_MIN:
            if (data_stack_ptr < 2)
            {
                printf("min -- stack underflow; needs <num1> <num2> on the stack!\n");
                return;
            }
            val1 = POP;
            val2 = POP;
            push((intptr_t)val1 < (intptr_t)val2 ? val1 : val2);
            NEXT;
        OP_FADD:
            if (data_stack_ptr < 2) { printf("f+ -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(b + a));
            NEXT;
        OP_FSUB:
            if (data_stack_ptr < 2) { printf("f- -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(b - a));
            NEXT;
        OP_FMUL:
            if (data_stack_ptr < 2) { printf("f* -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(b * a));
            NEXT;
        OP_FDIV:
            if (data_stack_ptr < 2) { printf("f/ -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(b / a));
            NEXT;
        OP_FMOD:
            if (data_stack_ptr < 2) { printf("f%% -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(fmod(b, a)));
            NEXT;
        OP_FABS:
            if (data_stack_ptr < 1) { printf("fabs -- stack underflow; needs <float>\n"); return; }
            push(dclang_float_to_cell(DCLANG_FABS(dclang_cell_to_float(POP))));
            NEXT;
        OP_FMIN:
            if (data_stack_ptr < 2) { printf("fmin -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(fmin(b, a)));
            NEXT;
        OP_FMAX:
            if (data_stack_ptr < 2) { printf("fmax -- stack underflow; needs <float1> <float2>\n"); return; }
            a = dclang_cell_to_float(POP); b = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(fmax(b, a)));
            NEXT;
        OP_MAX:
            if (data_stack_ptr < 2)
            {
                printf("max -- stack underflow; needs <num1> <num2> on the stack!\n");
                return;
            }
            val1 = POP;
            val2 = POP;
            push((intptr_t)val1 > (intptr_t)val2 ? val1 : val2);
            NEXT;
        OP_ROUND:
            if (data_stack_ptr < 1)
            {
                printf("fround -- stack underflow; needs <float>\n");
                return;
            }
            push((DCLANG_CELL)(intptr_t)round(dclang_cell_to_float(POP)));
            NEXT;
        OP_FLOOR:
            if (data_stack_ptr < 1)
            {
                printf("ffloor -- stack underflow; needs <float>\n");
                return;
            }
            push((DCLANG_CELL)(intptr_t)floor(dclang_cell_to_float(POP)));
            NEXT;
        OP_CEIL:
            if (data_stack_ptr < 1)
            {
                printf("fceil -- stack underflow; needs <float>\n");
                return;
            }
            push((DCLANG_CELL)(intptr_t)ceil(dclang_cell_to_float(POP)));
            NEXT;
        OP_ITOF:
            if (data_stack_ptr < 1) {
                printf("i>f -- stack underflow; needs an integer\n");
                return;
            }
            push(dclang_float_to_cell((DCLANG_FLT)(intptr_t)POP));
            NEXT;
        OP_FTOI: {
            if (data_stack_ptr < 1) {
                printf("f>i -- stack underflow; needs a float\n");
                return;
            }
            DCLANG_FLT floating = dclang_cell_to_float(POP);
            if (!isfinite(floating) || floating < (DCLANG_FLT)INTPTR_MIN ||
                floating >= -(DCLANG_FLT)INTPTR_MIN) {
                printf("f>i -- floating value outside signed integer range\n");
                return;
            }
            push((DCLANG_CELL)(intptr_t)floating);
            NEXT;
        }
        // scientific math words
        OP_POWER:
            if (data_stack_ptr < 2)
            {
                printf("fpow -- stack underflow; needs <float1> <float2>\n");
                return;
            }
            DCLANG_FLT raise = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(DCLANG_POW(dclang_cell_to_float(POP), raise)));
            NEXT;
        OP_SQRT:
            if (data_stack_ptr < 1)
            {
                printf("fsqrt -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(DCLANG_SQRT(dclang_cell_to_float(POP))));
            NEXT;
        OP_EXP:
            if (data_stack_ptr < 1)
            {
                printf("fexp -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(DCLANG_EXP(dclang_cell_to_float(POP))));
            NEXT;
        OP_LOG:
            if (data_stack_ptr < 1)
            {
                printf("flog -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(DCLANG_LOG(dclang_cell_to_float(POP))));
            NEXT;
        OP_LOG2:
            if (data_stack_ptr < 1)
            {
                printf("flog2 -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(log2(dclang_cell_to_float(POP))));
            NEXT;
        OP_LOG10:
            if (data_stack_ptr < 1)
            {
                printf("flog10 -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(DCLANG_LOG10(dclang_cell_to_float(POP))));
            NEXT;
        OP_E:
            push(dclang_float_to_cell((DCLANG_FLT)M_E));
            NEXT;
        // Trig, pi, etc.
        OP_PI:
            push(dclang_float_to_cell((DCLANG_FLT)M_PI));
            NEXT;
        OP_SINE:
            if (data_stack_ptr < 1)
            {
                printf("fsin -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(DCLANG_SIN(dclang_cell_to_float(POP))));
            NEXT;
        OP_COS:
            if (data_stack_ptr < 1)
            {
                printf("fcos -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(DCLANG_COS(dclang_cell_to_float(POP))));
            NEXT;
        OP_TAN:
            if (data_stack_ptr < 1)
            {
                printf("ftan -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(DCLANG_TAN(dclang_cell_to_float(POP))));
            NEXT;
        OP_ASINE:
            if (data_stack_ptr < 1)
            {
                printf("fasin -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(asin(dclang_cell_to_float(POP))));
            NEXT;
        OP_ACOS:
            if (data_stack_ptr < 1)
            {
                printf("facos -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(acos(dclang_cell_to_float(POP))));
            NEXT;
        OP_ATAN:
            if (data_stack_ptr < 1)
            {
                printf("fatan -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(atan(dclang_cell_to_float(POP))));
            NEXT;
        OP_ATAN2:
            if (data_stack_ptr < 2)
            {
                printf("fatan2 -- stack underflow; needs <float1> <float2>\n");
                return;
            }
            DCLANG_FLT x = dclang_cell_to_float(POP);
            DCLANG_FLT y = dclang_cell_to_float(POP);
            push(dclang_float_to_cell(atan2(y, x)));
            NEXT;
        OP_SINH:
            if (data_stack_ptr < 1)
            {
                printf("fsinh -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(sinh(dclang_cell_to_float(POP))));
            NEXT;
        OP_COSH:
            if (data_stack_ptr < 1)
            {
                printf("fcosh -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(cosh(dclang_cell_to_float(POP))));
            NEXT;
        OP_TANH:
            if (data_stack_ptr < 1)
            {
                printf("ftanh -- stack underflow; needs <float>\n");
                return;
            }
            push(dclang_float_to_cell(DCLANG_TANH(dclang_cell_to_float(POP))));
            NEXT;
        // randomness
        OP_RAND:
            push(dclang_float_to_cell((DCLANG_FLT)rand()/(DCLANG_FLT)RAND_MAX));
            NEXT;
        // variables
        OP_VARIABLE:
            next_var = vars_idx++;
            var_keys[var_map_idx] = dclang_strdup(get_token());
            var_vals[var_map_idx++] = next_var;
            NEXT;
        OP_PEEK:
            if (data_stack_ptr < 1)
            {
                printf("@ -- stack underflow; needs <variable> on the stack!\n");
                return;
            }
            idx = (DCLANG_PTR)POP;
            if (idx < 0 || idx > NUMVARS)
            {
                printf("@ -- variable slot number %lu is out-of-range!\n", idx);
                return;
            }
            push(vars[idx]);
            NEXT;
        OP_PEEKOFFSET:
            if (data_stack_ptr < 2)
            {
                printf("+@ -- stack underflow; needs <variable> <offset> on the stack!\n");
                return;
            }
            offset = (DCLANG_PTR)POP;
            idx = (DCLANG_PTR)POP;
            if (idx+offset < 0 || idx+offset > NUMVARS)
            {
                printf("+@ -- variable slot number %lu is out-of-range!\n", idx);
                return;
            }
            push(vars[idx+offset]);
            NEXT;
        OP_POKE:
            if (data_stack_ptr < 2)
            {
                printf("! -- stack underflow; needs <val> <variable> on the stack!\n");
                return;
            }
            idx = (DCLANG_PTR)POP;
            if (idx < 0 || idx > NUMVARS)
            {
                printf("! -- variable slot number out-of-range!\n");
                return;
            }
            val = POP;
            vars[idx] = val;
            NEXT;
        OP_POKE_INC:
            if (data_stack_ptr < 1)
            {
                printf("inc! -- stack underflow; needs <variable> on the stack!\n");
                return;
            }
            idx = (DCLANG_PTR)POP;
            if (idx < 0 || idx > NUMVARS)
            {
                printf("inc! -- variable slot number out-of-range!\n");
                return;
            }
            vars[idx] += 1;
            NEXT;
        OP_POKEOFFSET_INC:
            if (data_stack_ptr < 2)
            {
                printf("+inc! -- stack underflow; needs <variable> <offset> on the stack!\n");
                return;
            }
            offset = (DCLANG_PTR)POP;
            idx = (DCLANG_PTR)POP;
            if (idx+offset < 0 || idx+offset > NUMVARS)
            {
                printf("+inc! -- variable slot number out-of-range!\n");
                return;
            }
            vars[idx+offset] += 1;
            NEXT;
        OP_POKEOFFSET_INCN:
            if (data_stack_ptr < 2)
            {
                printf("+incn! -- stack underflow; needs <increment> <variable> <offset> on the stack!\n");
                return;
            }
            offset = (DCLANG_PTR)POP;
            idx = (DCLANG_PTR)POP;
            if (idx+offset < 0 || idx+offset > NUMVARS)
            {
                printf("+incn! -- variable slot number out-of-range!\n");
                return;
            }
            val = POP;
            vars[idx+offset] += val;
            NEXT;
        OP_POKEOFFSET_SETN:
            if (data_stack_ptr < 2)
            {
                printf("+setn! -- stack underflow; needs <val-to-set> <variable> <offset> on the stack!\n");
                return;
            }
            offset = (DCLANG_PTR)POP;
            idx = (DCLANG_PTR)POP;
            if (idx+offset < 0 || idx+offset > NUMVARS)
            {
                printf("+setn! -- variable slot number out-of-range!\n");
                return;
            }
            val = POP;
            vars[idx+offset] = val;
            NEXT;
        OP_ALLOT:
            if (data_stack_ptr < 1)
            {
                printf("allot -- stack underflow; needs <num-of-slots> value on the stack!\n");
                return;
            }
            vars_idx += (DCLANG_PTR)POP - 1;
            NEXT;
        OP_CREATE:
            next_var = vars_idx++;
            var_keys[var_map_idx] = dclang_strdup(get_token());
            var_vals[var_map_idx++] = next_var;
            --vars_idx;
            NEXT;
        OP_COMMA:
            if (data_stack_ptr < 1)
            {
                printf(", -- stack underflow; needs a <num> to push into a slot!\n");
                return;
            }
            val = POP;
            vars[vars_idx++] = val;
            NEXT;
        OP_HERE:
            push((DCLANG_PTR)vars_idx);
            NEXT;
        OP_CONSTANT:
            const_keys[const_idx] = dclang_strdup(get_token());
            const_vals[const_idx++] = POP;
            NEXT;
        // environment variables
        OP_ENVSET:
            if (data_stack_ptr < 2)
            {
                printf("envset -- needs <env_val> <env_key> strings on the stack.\n");
            }
            // grab the key from the stack
            env_key = (char *)(DCLANG_PTR)POP;
            env_key_addr = (DCLANG_PTR)env_key;
            if (env_key_addr < MIN_STR || env_key_addr > MAX_STR)
            {
                perror("envset -- String address for environment key out-of-range.\n");
                return;
            }
            // grab the value from the stack
            env_val = (char *)(DCLANG_PTR)POP;
            DCLANG_PTR env_val_addr = (DCLANG_PTR)env_val;
            if (env_val_addr < MIN_STR || env_val_addr > MAX_STR)
            {
                perror("envset -- String address for environment value out-of-range\n");
                return;
            }
            // set the key's value
            setenv(env_key, env_val, 1);
            // no value put on stack -- only side effect
            NEXT;
        OP_ENVGET:
            if (data_stack_ptr < 1)
            {
                printf("envget -- needs <env_key> string on the stack.\n");
            }
            // grab the key
            env_key = (char *)(DCLANG_PTR)POP;
            env_key_addr = (DCLANG_PTR)env_key;
            if (env_key_addr < MIN_STR || env_key_addr > MAX_STR)
            {
                perror("envget -- String address for hash key out-of-range.\n");
                return;
            }
            env_val = getenv(env_key);
            DCLANG_PTR val_addr = (DCLANG_PTR)env_val;
            if (val_addr > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = val_addr;
            }
            if ((val_addr != 0) && (val_addr < MIN_STR || MIN_STR == 0))
            {
                MIN_STR = val_addr;
            }
            push(val_addr);
            NEXT;
        // sorting
        OP_SORTNUMS:
            if (data_stack_ptr < 2)
            {
                printf("sortnums -- needs <arrstart_index> <size> on the stack.\n");
                return;
            }
            arrsize = (DCLANG_INT)POP;
            arrstart = (DCLANG_PTR)POP;
            qsort((void *)(vars+arrstart), arrsize, sizeof(DCLANG_CELL), compare_cells);
            NEXT;
        OP_SORTFLOATS:
            if (data_stack_ptr < 2)
            {
                printf("fsortnums -- needs <arrstart_index> <size> on the stack.\n");
                return;
            }
            arrsize = (DCLANG_INT)POP;
            arrstart = (DCLANG_PTR)POP;
            qsort((void *)(vars+arrstart), arrsize, sizeof(DCLANG_CELL), compare_float_cells);
            NEXT;
        OP_SORTSTRS:
            if (data_stack_ptr < 2)
            {
                printf("sortstrs -- needs <arrstart_index> <size> on the stack.\n");
            }
            arrsize = (DCLANG_PTR)POP;
            arrstart = (DCLANG_PTR)POP;
            qsort((void *)(vars+arrstart), arrsize, sizeof(DCLANG_CELL), compare_strings);
            NEXT;
        // global hash table
        OP_HASHSET:
            if (data_stack_ptr < 2)
            {
                printf("h! -- stack underflow; needs <value> <key-string> on the stack!\n");
                return;
            }
            // grab the key
            key = (const char *)(DCLANG_PTR)POP;
            key_addr = (DCLANG_PTR)key;
            if (key_addr < MIN_STR || key_addr > MAX_STR)
            {
                perror("h! -- String address for hash key out-of-range.\n");
                return;
            }
            // check if we should increment a unique key count for later
            void *existing_val = hget(global_hash_table, key);
            // grab the value
            hvalue = (void *)(DCLANG_PTR)POP;
            confirm = hset(global_hash_table, key, hvalue);
            if ((confirm != NULL) && (existing_val == NULL))
            {
                if (hashwords_cnt >= hashwords_size)
                {
                    size_t old_hashwords_size = hashwords_size;
                    hashwords_size *= 2;
                    hashwords = (char **)dclang_realloc(
                        hashwords,
                        old_hashwords_size * sizeof(*hashwords),
                        hashwords_size * sizeof(*hashwords)
                    );
                }
                hashwords[hashwords_cnt] = key;
                ++hashwords_cnt;
            }
            NEXT;
        OP_HASHGET:
            if (data_stack_ptr < 1)
            {
                printf("h@ -- stack underflow; needs a <key-string> on the stack!\n");
                return;
            }
            // grab the key
            key = (char *)(DCLANG_PTR)POP;
            key_addr = (DCLANG_PTR)key;
            if (key_addr < MIN_STR || key_addr > MAX_STR)
            {
                perror("h@ -- String address for hash key out-of-range.\n");
                return;
            }
            // grab the value
            hvalue = hget(global_hash_table, key);
            if (hvalue == NULL)
            {
                push(0);
            } else {
                push((DCLANG_PTR)(char *)hvalue);
            }
            NEXT;
        OP_HASHKEYS:
            if (data_stack_ptr < 1)
            {
                printf("hkeys -- stack underflow; needs an <key_idx> on stack!\n");
                return;
            }
            // grab the key index
            DCLANG_PTR keyidx = (DCLANG_PTR)POP;
            push((DCLANG_PTR)hashwords[keyidx]);
            NEXT;
        // trees
        OP_TREEMAKE:
            tree_roots_idx += 1;
            if (tree_roots_idx > (NUM_TREE_ROOTS - 1))
            {
                printf("tmake -- tree root limit reached!\n");
                printf("You can change the limit when compiling via the NUM_TREE_ROOTS variable\n");
                return;
            }
            push((DCLANG_PTR)tree_roots_idx);
            NEXT;
        OP_TREEGET:
            if (data_stack_ptr < 2)
            {
                printf("t@ -- stack underflow! needs <tree_root> <keystr> on the stack.\n");
                printf("You can make a root node via 'tmake', and assign it to a variable ");
                printf("so it can be referred to later.\n");
                return;
            }
            // Pop args
            search_key = (char *)(DCLANG_PTR)POP;
            tree_idx = (DCLANG_PTR)POP;
            struct tree_entry dummy_tree;
            dummy_tree.key = search_key;
            dummy_tree.value = 0;
            retval = tfind(&dummy_tree, &tree_roots[tree_idx], tree_compare_func);
            if (retval == NULL)
            {
                push((DCLANG_PTR)0);
            } else {
                push((*(struct tree_entry **)retval)->value);
            }
            NEXT;
        OP_TREESET:
            if (data_stack_ptr < 3)
            {
                printf("t! -- stack underflow! needs <tree_root> <keystr> <val> on the stack.\n");
                printf("You can make a root node via 'tmake', and assign it to a variable ");
                printf("so it can be referred to later.\n");
                return;
            }
            // Pop args
            tree_val = POP;
            search_key = (char *)(DCLANG_PTR)POP;
            tree_idx = (DCLANG_PTR)POP;
            struct tree_entry lookup = { .key = search_key };
            retval = tfind(&lookup, &tree_roots[tree_idx], tree_compare_func);
            if (retval) {
                (*(struct tree_entry **)retval)->value = tree_val;
            } else {
                te = make_tree_entry(search_key, tree_val);
                tsearch(te, &tree_roots[tree_idx], tree_compare_func);
            }
            push(tree_val);
            NEXT;
        OP_TREEWALK:
            if (data_stack_ptr < 1) {
                printf("twalk -- stack underflow! needs <tree_root> on the stack.\n");
                return;
            }
            tree_idx = (DCLANG_PTR)POP;
            twalk(tree_roots[tree_idx], print_node);
            NEXT;
        OP_TREEDELETE:
            if (data_stack_ptr < 2) {
                printf("tdel -- stack underflow! needs <tree_root> <key> on the stack.\n");
                return;
            }
            // Pop args
            search_key = (char *)(DCLANG_PTR)POP;
            tree_idx = (DCLANG_PTR)POP;
            te_del = make_tree_entry(search_key, 0);
            tdelete(te_del, &tree_roots[tree_idx], tree_compare_func);
            dclang_free(te_del);
            NEXT;
        OP_TREEDESTROY:
            if (data_stack_ptr < 1) {
                printf("tdestroy -- stack underflow! needs <tree_root> on the stack.\n");
                return;
            }
            tree_idx = (DCLANG_PTR)POP;
            tdestroy(tree_roots[tree_idx], dclang_free);
            tree_roots[tree_idx] = NULL;
            NEXT;
        // linked lists
        OP_LISTMAKE:
            // Allocate memory for the head node
            list = (struct Node *)dclang_malloc(sizeof(struct Node));
            // Set the head node to point to itself in both directions
            list->next = list;
            list->prev = list;
            // Push the pointer to the head node onto the stack
            push((DCLANG_PTR)list);
            NEXT;
        OP_LISTNEXT:
            if (data_stack_ptr < 1) {
                printf("_lnext -- stack underflow; needs <existing_list_node> on the stack!\n");
                return;
            }
            list_ptr = (DCLANG_PTR)POP;
            // Convert pointers to the actual node structure
            list = (struct Node *)list_ptr;
            next = list->next;
            push((DCLANG_PTR)next);
            NEXT;
        OP_LISTPUSH:
            if (data_stack_ptr < 2) {
                printf("lpush -- stack underflow; needs <list> <value> on the stack!\n");
                return;
            }
            // Pop args
            value = POP;
            list_ptr = (DCLANG_PTR)POP;
            // Convert pointers to the actual node structure
            list = (struct Node *)list_ptr;
            // Allocate memory for the new node
            new_node = (struct Node *)dclang_malloc(sizeof(struct Node));
            // Initialize the new node
            new_node->data = value;
            // Insert the new node before the head node (at the tail)
            insque(new_node, list->prev);
            NEXT;
        OP_LISTPOP:
            if (data_stack_ptr < 1) {
                printf("lpop -- stack underflow; needs <list> on the stack!\n");
                return;
            }
            // Pop arg
            list_ptr = (DCLANG_PTR)POP;
            // Convert pointers to the actual node structure
            list = (struct Node *)list_ptr;
            // Check if the list is empty
            if (list->next == list) {
                printf("lpop -- list is empty! ");
                return;
            }
            // Get the tail node
            tail_node = list->prev;
            // Remove the tail node from the list
            remque(tail_node);
            // Push the data of the tail node onto the stack
            push(tail_node->data);
            // Free the memory of the popped node
            dclang_free(tail_node);
            NEXT;
        OP_LISTSET:
            if (data_stack_ptr < 3) {
                printf("l! -- stack underflow; needs <list> <slot> <value> on the stack!\n");
                return;
            }
            // Pop args
            value = POP;
            slot = (DCLANG_LONG)POP;
            list_ptr = (DCLANG_PTR)POP;
            // Convert pointers to the actual node structure
            list = (struct Node *)list_ptr;
            // Find the Nth node in the linked list
            node = list;
            for (int i = 0; i < slot + 1; i++) {
                if (node->next == list) {
                    // Reached the end of the list
                    printf("l! -- slot out of bounds! ");
                    return;
                }
                node = node->next;
            }
            node->data = value;
            NEXT;
        OP_LISTGET:
            if (data_stack_ptr < 2) {
                printf("l@ -- stack underflow; needs <list> <slot> on the stack!\n");
                return;
            }
            // Pop args
            slot = (DCLANG_LONG)POP;
            list_ptr = (DCLANG_PTR)POP;
            // Convert pointers to the actual node structure
            list = (struct Node *)list_ptr;
            // Find the Nth node in the linked list
            node = list;
            for (int i = 0; i < slot + 1; i++) {
                if (node->next == list) {
                    // Reached the end of the list
                    printf("l@ -- slot out of bounds! ");
                    return;
                }
                node = node->next;
            }
            // Push the data of the node onto the stack
            push(node->data);
            NEXT;
        OP_LISTINSERT:
            if (data_stack_ptr < 3) {
                printf("lins -- stack underflow; needs <list> <slot> <value> on the stack!\n");
                return;
            }
            // Pop args
            value = POP;
            slot = (DCLANG_LONG)POP;
            list_ptr = (DCLANG_PTR)POP;
            // Convert pointers to the actual node structure
            list = (struct Node *)list_ptr;
            // Allocate memory for the new node
            new_node = (struct Node *)dclang_malloc(sizeof(struct Node));
            // Initialize the new node
            new_node->data = value;
            // Find the node before which to insert the new node
            node_before = list;
            for (int i = 0; i < slot; i++) {
                if (node_before->next == list) {
                    // Reached the end of the list
                    printf("lins -- slot out of bounds! ");
                    dclang_free(new_node);
                    return;
                }
                node_before = node_before->next;
            }
            // Insert the new node before the specified node
            insque(new_node, node_before);
            NEXT;
        OP_LISTREMOVE:
            if (data_stack_ptr < 2) {
                printf("lrem -- stack underflow; needs <list> <slot> on the stack!\n");
                return;
            }
            // Pop the node slot and list pointer and node slot from the stack
            slot = (DCLANG_LONG)POP;
            list_ptr = (DCLANG_PTR)POP;
            // Convert pointers to the actual node structure
            list = (struct Node *)list_ptr;
            // Find the node to remove
            node_to_remove = list;
            for (int i = 0; i < slot + 1; i++) {
                if (node_to_remove->next == list) {
                    // Reached the end of the list
                    printf("lrem -- slot out of bounds! ");
                    return;
                }
                node_to_remove = node_to_remove->next;
            }
            // Remove the specified node from the list
            remque(node_to_remove);
            // Free the memory of the removed node
            dclang_free(node_to_remove);
            NEXT;
        OP_LISTSIZE:
            if (data_stack_ptr < 1) {
                printf("lsize -- stack underflow; needs <list> on the stack!\n");
                return;
            }
            // Pop the list pointer from the stack
            list_ptr = POP;
            // Convert pointer to the actual node structure
            list = (struct Node *)list_ptr;
            // Initialize the size counter
            size = 0;
            // Traverse the linked list and count each node
            node = list->next;
            while (node != list) {
                size++;
                node = node->next;
            }
            // Push the size onto the stack
            push((DCLANG_LONG)size);
            NEXT;
        OP_LISTDELETE:
            if (data_stack_ptr < 1) {
                printf("ldel -- stack underflow; needs <list> on the stack!\n");
                return;
            }
            // Pop the list pointer from the stack
            list_ptr = (DCLANG_PTR)POP;
            // Convert pointer to the actual node structure
            list = (struct Node *)list_ptr;
            // Traverse the linked list and free each node in the 'next' direction
            node = list->next;
            while (node != list) {
                next = node->next;
                dclang_free(node);
                node = next;
            }
            // Free the head node
            // Reset the list to a blank head node
            list->next = list;
            list->prev = list;
            NEXT;
        // looping
        OP_TIMES:
            return_stack[return_stack_ptr++] = iptr;
            times_info[times_ptr++] = (DCLANG_LONG)POP;
            loop_counter[loop_counter_ptr++] = 0;
            NEXT;
        OP_EXITTIMES:
            loop_counter[--loop_counter_ptr] = 0;
            --return_stack_ptr;
            --times_ptr;
            NEXT;
        OP_AGAIN:
            if (++loop_counter[loop_counter_ptr - 1] < times_info[times_ptr - 1]) {
                iptr = return_stack[return_stack_ptr - 1];
            } else {
                loop_counter[--loop_counter_ptr] = 0;
                --return_stack_ptr;
                --times_ptr;
            }
            NEXT;
        OP_FOR:
            return_stack[return_stack_ptr++] = iptr;
            fl_stack[fl_ptr].step = (DCLANG_LONG)POP;
            loop_counter[loop_counter_ptr++] = (DCLANG_LONG)POP;
            fl_stack[fl_ptr++].limit = (DCLANG_LONG)POP;
            NEXT;
        OP_EXITFOR:
            --fl_ptr;
            loop_counter[--loop_counter_ptr] = 0;
            --return_stack_ptr;
            NEXT;
        OP_NEXT:
            if (fl_stack[fl_ptr - 1].step > 0) {
                if (loop_counter[loop_counter_ptr - 1] < \
                        (fl_stack[fl_ptr - 1].limit \
                         - fl_stack[fl_ptr - 1].step)) {
                    loop_counter[loop_counter_ptr - 1] += fl_stack[fl_ptr - 1].step;
                    iptr = return_stack[return_stack_ptr - 1];
                } else {
                    --fl_ptr;
                    loop_counter[--loop_counter_ptr] = 0;
                    --return_stack_ptr;
                }
            } else {
                if (loop_counter[loop_counter_ptr - 1] > \
                        (fl_stack[fl_ptr - 1].limit \
                         - fl_stack[fl_ptr - 1].step)) {
                    loop_counter[loop_counter_ptr - 1] += fl_stack[fl_ptr - 1].step;
                    iptr = return_stack[return_stack_ptr - 1];
                } else {
                    --fl_ptr;
                    loop_counter[--loop_counter_ptr] = 0;
                    --return_stack_ptr;
                }
            }
            NEXT;
        OP_I:
            push_no_check(loop_counter[loop_counter_ptr - 1]);
            NEXT;
        OP_J:
            push_no_check(loop_counter[loop_counter_ptr - 2]);
            NEXT;
        OP_K:
            push_no_check(loop_counter[loop_counter_ptr - 3]);
            NEXT;
        // jump if zero (false)
        OP_JUMPZ:
            truth = (DCLANG_LONG)POP;
            if (!truth) {
                iptr = (DCLANG_PTR)prog[iptr].param;
                goto *dispatch_table[prog[iptr].opcode];
            }
            NEXT;
        // unconditional jump
        OP_JUMPU:
            iptr = (DCLANG_PTR)prog[iptr].param;
            goto *dispatch_table[prog[iptr].opcode];
        // if-else-endif
        OP_IF:
            // mark our location
            return_stack[return_stack_ptr++] = iptr;
            // set jump location for 'else'...w/o 'where' location
            // will be filled in by 'else'
            prog[iptr].opcode = OP_JUMPZ;
            prog[iptr++].param = 0;
            return;  // only in def_mode = 1
        OP_ELSE: ;
            // get the last starting point of the 'if' clause
            DCLANG_LONG if_val = return_stack[--return_stack_ptr];
            // mark out current location on the return stack
            return_stack[return_stack_ptr++] = iptr;
            // set the unconditional jump, but no 'where' yet
            // (will be filled in later by 'endif')....
            prog[iptr].opcode = OP_JUMPU;
            prog[iptr].param = 0;
            // update old if val goto:
            prog[if_val].param = ++iptr;
            return;  // only in def_mode = 1
        OP_ENDIF: ;
            DCLANG_LONG last_val = return_stack[--return_stack_ptr];
            prog[last_val].param = iptr;
            return;  // only in def_mode = 1
        OP_CALL:
            locals_base_idx += NUMLOCALS;
            // mark where we are for restoration later
            return_stack[return_stack_ptr++] = iptr;
            // set word target; execute word target
            iptr = (DCLANG_PTR)prog[iptr].param;
            goto *dispatch_table[prog[iptr].opcode];
        OP_SET_LOCAL:
            idx = (DCLANG_PTR)prog[iptr].param;
            locals_vals[locals_base_idx + idx] = POP;
            NEXT;
        OP_GET_LOCAL:
            idx = (DCLANG_PTR)prog[iptr].param;
            push(locals_vals[locals_base_idx + idx]);
            NEXT;
        OP_RETURN:
            // restore locals_base_idx
            locals_base_idx -= NUMLOCALS;
            // restore the old iptr
            iptr = return_stack[--return_stack_ptr];
            NEXT;
        // time and date
        OP_CLOCK: {
            struct timespec now;
            clock_gettime(CLOCK_REALTIME, &now);
            push((DCLANG_CELL)(uint64_t)now.tv_sec);
            push((DCLANG_CELL)now.tv_nsec);
            NEXT;
        }
        OP_MONOCLOCK: {
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            time_t seconds = now.tv_sec - dclang_monoclock_origin.tv_sec;
            long nanoseconds = now.tv_nsec - dclang_monoclock_origin.tv_nsec;
            if (nanoseconds < 0) {
                --seconds;
                nanoseconds += 1000000000L;
            }
            DCLANG_FLT elapsed = (DCLANG_FLT)seconds +
                (DCLANG_FLT)nanoseconds * (DCLANG_FLT)1e-9;
            push(dclang_float_to_cell(elapsed));
            NEXT;
        }
        _OP_CLOCK_ADD: {
            if (data_stack_ptr < 3) {
                printf("_clock+ -- stack underflow; needs <seconds> <nanoseconds> <duration>\n");
                return;
            }
            DCLANG_FLT duration = dclang_cell_to_float(POP);
            int64_t nanoseconds = (int64_t)POP;
            int64_t seconds = (int64_t)(intptr_t)POP;
            if (!isfinite(duration)) {
                printf("_clock+ -- duration must be finite\n");
                return;
            }
            double whole_double = floor((double)duration);
            int64_t whole = (int64_t)whole_double;
            int64_t fractional = (int64_t)llround(
                ((double)duration - whole_double) * 1000000000.0);
            seconds += whole;
            nanoseconds += fractional;
            if (nanoseconds >= 1000000000LL) {
                seconds += nanoseconds / 1000000000LL;
                nanoseconds %= 1000000000LL;
            } else if (nanoseconds < 0) {
                int64_t borrow = (-nanoseconds + 999999999LL) / 1000000000LL;
                seconds -= borrow;
                nanoseconds += borrow * 1000000000LL;
            }
            push((DCLANG_CELL)seconds);
            push((DCLANG_CELL)nanoseconds);
            NEXT;
        }
        _OP_CLOCK_MOD: {
            if (data_stack_ptr < 3) {
                printf("_clock%% -- stack underflow; needs <seconds> <nanoseconds> <period>\n");
                return;
            }
            DCLANG_FLT period = dclang_cell_to_float(POP);
            uint64_t nanoseconds = (uint64_t)POP;
            uint64_t seconds = (uint64_t)POP;
            if (!(period > 0) || !isfinite(period) || nanoseconds >= 1000000000ULL) {
                printf("_clock%% -- invalid timestamp or period\n");
                return;
            }
            double phase = fmod((double)seconds + (double)nanoseconds * 1e-9,
                                (double)period);
            push(dclang_float_to_cell((DCLANG_FLT)phase));
            NEXT;
        }
        _OP_SLEEP_UNTIL: {
            if (data_stack_ptr < 2) {
                printf("_sleep_until -- stack underflow; needs <seconds> <nanoseconds>\n");
                return;
            }
            long nanoseconds = (long)POP;
            time_t seconds = (time_t)(intptr_t)POP;
            if (nanoseconds < 0 || nanoseconds >= 1000000000L) {
                printf("_sleep_until -- nanoseconds out of range\n");
                return;
            }
            struct timespec target = { .tv_sec = seconds, .tv_nsec = nanoseconds };
            /* Preserve the original clock_sleep.dc timing contract: let the OS
             * handle the coarse wait, then busy-watch the final five
             * milliseconds. clock_nanosleep() alone promises not to return
             * early, but ordinary scheduler wake latency is too large for the
             * MIDI synchronization this word was designed for. */
            struct timespec coarse = target;
            coarse.tv_nsec -= 5000000L;
            if (coarse.tv_nsec < 0) {
                --coarse.tv_sec;
                coarse.tv_nsec += 1000000000L;
            }
            int sleep_status;
#ifdef __APPLE__
            do {
                struct timespec now, remaining;
                clock_gettime(CLOCK_REALTIME, &now);
                remaining.tv_sec = coarse.tv_sec - now.tv_sec;
                remaining.tv_nsec = coarse.tv_nsec - now.tv_nsec;
                if (remaining.tv_nsec < 0) {
                    --remaining.tv_sec;
                    remaining.tv_nsec += 1000000000L;
                }
                if (remaining.tv_sec < 0 ||
                    (remaining.tv_sec == 0 && remaining.tv_nsec <= 0)) {
                    sleep_status = 0;
                    break;
                }
                sleep_status = nanosleep(&remaining, NULL) == 0 ? 0 : errno;
            } while (sleep_status == EINTR);
#else
            do {
                sleep_status = clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME,
                                               &coarse, NULL);
            } while (sleep_status == EINTR);
#endif
            if (sleep_status != 0)
                fprintf(stderr, "_sleep_until -- clock_nanosleep failed: %s\n",
                        strerror(sleep_status));
            if (sleep_status == 0) {
                struct timespec now;
                do {
                    clock_gettime(CLOCK_REALTIME, &now);
                } while (now.tv_sec < target.tv_sec ||
                         (now.tv_sec == target.tv_sec &&
                          now.tv_nsec < target.tv_nsec));
            }
            NEXT;
        }
        OP_EPOCH:
            gettimeofday(&tval, NULL);
            push(tval.tv_sec);
            NEXT;
        OP_EPOCH_TO_DT:
            if (data_stack_ptr < 1)
            {
                printf("epoch->dt -- needs <epoch_int> <output_format> on the stack.\n");
                return;
            }
            // input string setup
            fmt = (DCLANG_ULONG)POP;
            if (fmt < MIN_STR || fmt > MAX_STR)
            {
                printf("epoch->dt -- <output_format> string address out-of-range.\n");
                return;
            }
            DCLANG_ULONG in_epoch_uint = (DCLANG_ULONG)POP;
            time_t in_epoch = (time_t) in_epoch_uint;
            char tmbuf[256];
            memset(&tmbuf[0], 0, 256);
            struct tm *loctime = localtime(&in_epoch);
            if (strftime(tmbuf, 256, (char *) fmt, loctime) == 0)
            {
                printf("strftime, a low-level call of 'epoch->dt', returned an error.\n");
                return;
            }
            bufaddr = (DCLANG_PTR)tmbuf;
            if (bufaddr > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = bufaddr;
            }
            if (bufaddr < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = bufaddr;
            }
            push(bufaddr);
            NEXT;
        OP_DT_TO_EPOCH:
            if (data_stack_ptr < 2)
            {
                printf("dt->epoch: need <date> (like \"2020-01-01 12:14:13\") and <input_format> on the stack.\n");
                return;
            }
            // input string setup
            fmt = (DCLANG_ULONG)POP;
            DCLANG_ULONG to_conv = (DCLANG_ULONG)POP;
            if (fmt < MIN_STR || fmt > MAX_STR)
            {
                printf("dt->epoch -- <input_format> string address out-of-range.\n");
                return;
            }
            if (to_conv < MIN_STR || to_conv > MAX_STR)
            {
                printf("dt->epoch -- <date> string address out-of-range.\n");
                return;
            }
            // memset the dt_conv_tm
            struct tm dt_epoch_tm;
            memset(&dt_epoch_tm, 0, sizeof(dt_epoch_tm));
            // convert to broken time
            if (strptime((char *)to_conv, (char *) fmt, &dt_epoch_tm) == NULL)
            {
                printf("Conversion to broken time failed in 'dt->epoch'\n");
                return;
            }
            // do the conversion to seconds since epoch
            time_t res_time = mktime(&dt_epoch_tm);
            push((DCLANG_ULONG)res_time);
            NEXT;
        OP_SLEEP:
            if (data_stack_ptr < 1) {
                printf("sleep -- need a <time_in_secs> on the stack!\n");
                return;
            }
            DCLANG_FLT sleeptime = dclang_cell_to_float(POP);
            struct timespec t1, t2;
            t1.tv_sec = floor(sleeptime);
            t1.tv_nsec = round(fmod(sleeptime, 1) * 1000000000);
            nanosleep(&t1, &t2);
            NEXT;
        OP_CR:
            fprintf(ofp, "\n");
            NEXT;
        OP_PRINT:
            if (data_stack_ptr < 1)
            {
                printf("print -- stack underflow; need a valid <str_pointer> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr == 0)
            {
                printf("print -- Nothing to print.\n");
                return;
            }
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("print -- String address out-of-range.\n");
                return;
            }
            fprintf(ofp, "%s", (char *) str_ptr_addr);
            fflush(ofp);
            NEXT;
        OP_EMIT:
            if (data_stack_ptr < 1)
            {
                printf("emit -- stack underflow; need <char_num> between 0 and 127 on the stack!\n");
                return;
            }
            char char_code = (char) POP;
            fprintf(ofp, "%c", char_code);
            fflush(ofp);
            NEXT;
        OP_UEMIT:
            if (data_stack_ptr < 1)
            {
                printf("uemit -- stack underflow; need <char_num> between 0x00 and 0x10FFFF on the stack!\n");
                return;
            }
            long unsigned long uchar_code = (long unsigned long) POP;
            long ulen = utf8_encode(utf8_buf, uchar_code);
            fprintf(ofp, "%s", utf8_buf);
            fflush(ofp);
            NEXT;
        OP_STEREO_OUT32:
            if (data_stack_ptr < 2) {
                printf("_stereo_out32 -- stack underflow; needs <left> <right>\n");
                return;
            }
            double r_out = dclang_cell_to_float(POP);
            double l_out = dclang_cell_to_float(POP);
            // clamp
            if (l_out > 1.0)  l_out =  1.0;
            if (l_out < -1.0) l_out = -1.0;
            if (r_out > 1.0)  r_out =  1.0;
            if (r_out < -1.0) r_out = -1.0;
            // scale + convert
            int32_t l_int_out = (int32_t)lrint(l_out * 2147483647.0);
            int32_t r_int_out = (int32_t)lrint(r_out * 2147483647.0);
            audio_write_stereo_s32le(l_int_out, r_int_out);
            NEXT;
        OP_STEREO_IN32: ;
            int32_t l_int_in = 0;
            int32_t r_int_in = 0;
            if (!audio_read_stereo_s32le(&l_int_in, &r_int_in)) {
                push(dclang_float_to_cell(0.0));
                push(dclang_float_to_cell(0.0));
                NEXT;
            }
            double l_dbl_in = (double)l_int_in / 2147483647.0;
            double r_dbl_in = (double)r_int_in / 2147483647.0;
            // clamp
            if (l_dbl_in > 1.0) l_dbl_in = 1.0;
            if (l_dbl_in < -1.0) l_dbl_in = -1.0;
            if (r_dbl_in > 1.0) r_dbl_in = 1.0;
            if (r_dbl_in < -1.0) r_dbl_in = -1.0;
            push(dclang_float_to_cell(l_dbl_in));
            push(dclang_float_to_cell(r_dbl_in));
            NEXT;
        OP_ISALNUM:
            if (data_stack_ptr < 1)
            {
                printf("isalnum -- stack underflow; need <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("isalnum -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (isalnum(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISALPHA:
            if (data_stack_ptr < 1)
            {
                printf("isalpha -- stack underflow; need <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("isalpha -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (isalpha(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISCNTRL:
            if (data_stack_ptr < 1)
            {
                printf("iscntrl -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("iscntrl -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (iscntrl(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISDIGIT:
            if (data_stack_ptr < 1)
            {
                printf("isdigit -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("isdigit -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (isdigit(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISGRAPH:
            if (data_stack_ptr < 1)
            {
                printf("isgraph -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("isgraph -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (isgraph(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISLOWER:
            if (data_stack_ptr < 1)
            {
                printf("islower -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("islower -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (islower(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISPRINT:
            if (data_stack_ptr < 1)
            {
                printf("isprint -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("isprint -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (isprint(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISPUNCT:
            if (data_stack_ptr < 1)
            {
                printf("ispunct -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("ispunct -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (ispunct(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISSPACE:
            if (data_stack_ptr < 1)
            {
                printf("isspace -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("isspace -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (isspace(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISUPPER:
            if (data_stack_ptr < 1)
            {
                printf("isupper -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("isupper -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (isupper(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_ISXDIGIT:
            if (data_stack_ptr < 1)
            {
                printf("isxdigit -- stack underflow; need a <string_char> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("isxdigit -- String address out-of-range.");
                return;
            }
            char_ptr = (char *) str_ptr_addr;
            if (isxdigit(char_ptr[0])) {
                push((DCLANG_LONG)-1);
            } else {
                push((DCLANG_LONG)0);
            }
            NEXT;
        OP_TOHEX:
            if (data_stack_ptr < 1)
            {
                printf("tohex -- stack underflow! Needs a <number> on the stack\n");
                return;
            }
            DCLANG_LONG val = (DCLANG_LONG)POP;
            bufsize = snprintf(NULL, 0, "0x%.2lx", val);
            str = dclang_malloc(bufsize + 1);
            snprintf(str, bufsize + 1, "0x%.2lx", val);
            str_ptr_addr = (DCLANG_PTR)str;
            if (str_ptr_addr < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = str_ptr_addr;
            }
            if (str_ptr_addr + bufsize + 1 > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = str_ptr_addr + bufsize + 1;
            }
            push((DCLANG_PTR)str_ptr_addr);
            NEXT;
        OP_TOSTR:
            if (data_stack_ptr < 1)
            {
                printf("tostr -- needs a <number> on stack!\n");
                return;
            }
            intptr_t var = (intptr_t)POP;
            bufsize = snprintf(NULL, 0, "%" PRIdPTR, var);
            str = dclang_malloc(bufsize + 1);
            snprintf(str, bufsize + 1, "%" PRIdPTR, var);
            str_ptr_addr = (DCLANG_PTR)str;
            if (str_ptr_addr < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = str_ptr_addr;
            }
            if (str_ptr_addr + bufsize + 1 > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = str_ptr_addr + bufsize + 1;
            }
            push((DCLANG_PTR)str_ptr_addr);
            NEXT;
        OP_TONUM:
            if (data_stack_ptr < 1)
            {
                printf("tonum -- needs a <str-pointer> on stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("tonum -- String address out-of-range.\n");
                return;
            }
            str = (char *) str_ptr_addr;
            DCLANG_CELL num;
            if (!dclang_parse_number(str, &num)) {
                printf("tonum -- invalid number: %s\n", str);
                dclang_free(str);
                return;
            }
            push(num);
            dclang_free(str);
            NEXT;
        OP_ORD:
            if (data_stack_ptr < 1)
            {
                printf("ord -- stack underflow! Needs a <single-character-in-double-quotes> on the stack.\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < (DCLANG_PTR)&memory_pool)
            {
                perror("ord -- String address out-of-range.\n");
                return;
            }
            char *string_loc = (char *) str_ptr_addr;
            push((unsigned char) *string_loc);
            NEXT;
        OP_TOLOWER:
            if (data_stack_ptr < 1)
            {
                printf("tolower -- needs a <source_str> pointer on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("tolower -- String address out-of-range.\n");
                return;
            }
            str = (char *) str_ptr_addr;
            buflen = (DCLANG_PTR)strlen(str);
            buf = (char *) dclang_malloc(buflen);
            str_ptr_addr = (DCLANG_PTR)buf;
            i = 0;
            ch = 0;
            while(*(str + i)) {
              ch = (int) *(str + i);
              memset(buf + i, tolower(ch), 1);
              i++;
            }
            if (str_ptr_addr < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = str_ptr_addr;
            }
            if (str_ptr_addr + buflen > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = str_ptr_addr + buflen;
            }
            push((DCLANG_PTR)buf);
            NEXT;
        OP_TOUPPER:
            if (data_stack_ptr < 1)
            {
                printf("toupper -- needs a <source_str> pointer on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("toupper -- String address out-of-range.\n");
                return;
            }
            str = (char *) str_ptr_addr;
            buflen = (DCLANG_PTR)strlen(str);
            buf = (char *) dclang_malloc(buflen);
            str_ptr_addr = (DCLANG_PTR)buf;
            i = 0;
            ch = 0;
            while(*(str + i)) {
              ch = (int) *(str + i);
              memset(buf + i, toupper(ch), 1);
              i++;
            }
            if (str_ptr_addr < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = str_ptr_addr;
            }
            if (str_ptr_addr + buflen > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = str_ptr_addr + buflen;
            }
            push((DCLANG_PTR)buf);
            NEXT;
        OP_STRLEN:
            if (data_stack_ptr < 1)
            {
                printf("strlen -- stack underflow; needs a <str> on the stack!\n");
                return;
            }
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("strlen -- String address out-of-range.\n");
                return;
            }
            str = (char *) str_ptr_addr;
            push((DCLANG_PTR)strlen(str));
            NEXT;
        OP_STREQ:
            if (data_stack_ptr < 2)
            {
                printf("str= -- stack underflow; need <str> <str> on the stack!\n");
                return;
            }
            str_ptr_addr2 = (DCLANG_PTR)POP;
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("strlen -- First given string address out-of-range.\n");
                return;
            }
            if (str_ptr_addr2 < MIN_STR || str_ptr_addr2 > MAX_STR)
            {
                perror("strlen -- Second given string address out-of-range.\n");
                return;
            }
            str1 = (char *) str_ptr_addr;
            str2 = (char *) str_ptr_addr2;
            push(((DCLANG_LONG)strcmp(str1, str2) == 0) * -1);
            NEXT;
        OP_STRLT:
            if (data_stack_ptr < 2)
            {
                printf("str< -- stack underflow; need <str> <str> on the stack!\n");
                return;
            }
            str_ptr_addr2 = (DCLANG_PTR)POP;
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("str< -- First given string address out-of-range.\n");
                return;
            }
            if (str_ptr_addr2 < MIN_STR || str_ptr_addr2 > MAX_STR)
            {
                perror("str< -- Second given string address out-of-range\n");
                return;
            }
            str1 = (char *) str_ptr_addr;
            str2 = (char *) str_ptr_addr2;
            push(((DCLANG_LONG)strcmp(str1, str2) < 0) * -1);
            NEXT;
        OP_STRGT:
            if (data_stack_ptr < 2)
            {
                printf("str> -- stack underflow; need <str> <str> on the stack!\n");
                return;
            }
            str_ptr_addr2 = (DCLANG_PTR)POP;
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("str> -- First given string address out-of-range\n");
                return;
            }
            if (str_ptr_addr2 < MIN_STR || str_ptr_addr2 > MAX_STR)
            {
                perror("str> -- Second given string address out-of-range.\n");
                return;
            }
            str1 = (char *) str_ptr_addr;
            str2 = (char *) str_ptr_addr2;
            push(((DCLANG_LONG)strcmp(str1, str2) > 0) * -1);
            NEXT;
        OP_STRFIND:
            if (data_stack_ptr < 2)
            {
                printf("strfind -- needs <haystack> <needle> string pointers on stack!\n");
                return;
            }
            str_ptr_addr2 = (DCLANG_PTR)POP;
            str_ptr_addr = (DCLANG_PTR)POP;
            if (str_ptr_addr < MIN_STR || str_ptr_addr > MAX_STR)
            {
                perror("strfind -- 'haystack' (first) string address out-of-range.\n");
                return;
            }
            if (str_ptr_addr2 < MIN_STR || str_ptr_addr2 > MAX_STR)
            {
                perror("strfind -- 'needle' (second) string address out-of-range.\n");
                return;
            }
            str1 = (char *) str_ptr_addr;
            str2 = (char *) str_ptr_addr2;
            push((DCLANG_LONG)strstr(str1, str2));
            NEXT;
        OP_STRSPN:
            if (data_stack_ptr < 2)
            {
                printf("strspn -- needs <str> <test_chars_str> pointers on the stack!\n");
                return;
            }
            delim = (DCLANG_PTR)POP;
            strpt = (DCLANG_PTR)POP;
            if ((delim != 0) && (delim < MIN_STR || delim > MAX_STR))
            {
                perror("strspn -- <delim> string address out-of-range.\n");
                return;
            }
            if (strpt < MIN_STR || strpt > MAX_STR)
            {
                perror("strspn -- <str> string address out-of-range.\n");
                return;
            }
            push((DCLANG_LONG)strspn((char *)strpt, (char *)delim));
            NEXT;
        OP_STRCSPN:
            if (data_stack_ptr < 2)
            {
                printf("strcspn -- needs <str> <test_chars_str> pointers on the stack!\n");
                return;
            }
            delim = (DCLANG_PTR)POP;
            strpt = (DCLANG_PTR)POP;
            if ((delim != 0) && (delim < MIN_STR || delim > MAX_STR))
            {
                perror("strcspn -- <test_chars_str> string address out-of-range.\n");
                return;
            }
            if (strpt < MIN_STR || strpt > MAX_STR)
            {
                perror("strcspn -- <str> string address out-of-range.");
                return;
            }
            push((DCLANG_LONG)strcspn((char *)strpt, (char *)delim));
            NEXT;
        OP_STRTOK:
            if (data_stack_ptr < 3)
            {
                printf("strtok -- needs <str> <delim> <saveptr> string pointers on stack!\n");
                printf("<saveptr> should be a variable slot declared with `var`, without being dereferenced with `@`.\n");
                printf("e.g.:\n\nvar mysave\n\"split.this.string!\" \".\" mysave strtok print cr\n");
                printf("split\nnull \".\" mysave strtok print cr\n");
                printf("this\nnull \".\" mysave strtok print cr\n");
                printf("string!\n\n");
                return;
            }
            DCLANG_PTR savepoint = (DCLANG_PTR)POP;
            char **savepoint_ptr = (char **) &vars[savepoint];
            delim = (DCLANG_PTR)POP;
            strpt = (DCLANG_PTR)POP;
            if ((strpt != 0) && (strpt < MIN_STR || strpt > MAX_STR))
            {
                perror("strtok -- <str> (first) string address out-of-range.\n");
                return;
            }
            if (delim < MIN_STR || delim > MAX_STR)
            {
                perror("strtok -- <delim> (second) string address out-of-range.\n");
                return;
            }
            push((DCLANG_LONG)strtok_r((char *)strpt, (char *)delim, savepoint_ptr));
            NEXT;
        OP_MEMPCPY:
            if (data_stack_ptr < 3)
            {
                printf("mempcpy -- needs <dest> <source> <size> on stack!\n");
                return;
            }
            size = (DCLANG_PTR)POP;
            DCLANG_PTR source = (DCLANG_PTR)POP;
            dest = (DCLANG_PTR)POP;
            if ((dest != 0) && (dest < MIN_STR || dest > MAX_STR))
            {
                perror("mempcpy -- <dest> string address out-of-range.\n");
                return;
            }
            if (source < MIN_STR || source > MAX_STR)
            {
                perror("mempcpy -- <source> string address out-of-range.\n");
                return;
            }
            push(
                (DCLANG_PTR)memcpy(
                (char *)dest, (char *)source, (DCLANG_PTR)size) + size
            );
            NEXT;
        OP_MEMSET:
            if (data_stack_ptr < 3)
            {
                printf("memset -- needs <dest_str> <char-int> <times-int> on stack!\n");
                return;
            }
            DCLANG_PTR times = (DCLANG_PTR)POP;
            DCLANG_PTR chr = (DCLANG_PTR)POP;
            dest = (DCLANG_PTR)POP;
            if ((dest != 0) && (dest < MIN_STR || dest > MAX_STR))
            {
                perror("memset -- <dest> string address out-of-range.\n");
                return;
            }
            push((DCLANG_PTR)memset((char *)dest, (int)chr, (int)times));
            NEXT;
        OP_MKBUF:
            if (data_stack_ptr < 1)
            {
                printf("Stack_underflow!\n");
                printf("mkbuf needs <size-as-integer> on the stack\n");
            }
            size = (DCLANG_PTR)POP;
            buf = (char *) dclang_malloc(size);
            memset(buf, 0, size);
            DCLANG_PTR advance = (DCLANG_PTR)strlen(buf);
            bufaddr = (DCLANG_PTR)buf;
            bufaddr += advance;
            // update print safety:
            if (bufaddr < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = bufaddr;
            }
            if (bufaddr + size + 1 > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = bufaddr + size + 1;
            }
            // done updating
            push(bufaddr);
            NEXT;
        OP_FREE:
            if (data_stack_ptr < 1)
            {
                printf("free -- stack underflow! N.B. `free` will only act on an allocated item in reverse stack order.\n");
                printf("This means that you can free memory in reverse order, starting from most recently allocated.\n");
                return;
            }
            DCLANG_PTR loc_PTR = (DCLANG_PTR)POP;
            dclang_free((char *) loc_PTR);
            NEXT;
        OP_MARK:
            dclang_mark();
            NEXT;
        OP_REWIND:
            dclang_rewind();
            NEXT;
        OP_MEMUSED: ;
            DCLANG_FLT memused = (DCLANG_FLT)(((float) unused_mem_idx) / ((float) MEMSIZE));
            push(dclang_float_to_cell(memused));
            NEXT;
        OP_IMPORT:
            if (data_stack_ptr < 1) {
                printf("import -- stack underflow! ");
            }
            char *importfile = (char *)(unsigned long) POP;
            dclang_import(importfile);
            NEXT;
        OP_FILEOPEN:
            if (data_stack_ptr < 2)
            {
                printf("Stack underflow!\n");
                printf("fopen needs <filename> <open-mode> on the stack\n");
                return;
            }
            // file mode string
            mode = (char *)(DCLANG_PTR)POP;
            // file path
            path = (char *)(DCLANG_PTR)POP;
            // if mode is read or append, file must exist:
            if ( (access(path, F_OK) == -1)
                 && ( !strcmp("r", mode) || !strcmp("r+", mode) ) )
            {
                printf("The file named %s doesn't appear to exist, " \
                       "or cannot be accessed.\n", path);
                push((DCLANG_INT)-1);
            } else {
                file = fopen(path, mode);
                push((DCLANG_PTR)file);
            }
            NEXT;
        OP_FILEMEMOPEN:
            if (data_stack_ptr < 3)
            {
                printf("Stack underflow!\n");
                printf("fmemopen needs <buf (can be 0)> <size> <open-mode> on the stack\n");
                return;
            }
            mode = (char *)(DCLANG_PTR)POP;
            size = (DCLANG_PTR)POP;
            bufaddr = (DCLANG_PTR)POP;
            file = fmemopen((void *)bufaddr, size, mode);
            push((DCLANG_PTR)file);
            NEXT;
        OP_FILECLOSE:
            if (data_stack_ptr < 1)
            {
                printf("Stack underflow!\n");
                printf("fclose needs <file_pointer> on the stack\n");
                return;
            }
            file = (FILE *)(DCLANG_PTR)POP;
            fclose(file);
            NEXT;
        OP_FILEREAD:
            if (data_stack_ptr < 3)
            {
                printf("Stack underflow!\n");
                printf("fread needs <buf_pointer> <number-of-bytes> <file_pointer> on the stack\n");
                return;
            }
            file = (FILE *)(DCLANG_PTR)POP;
            DCLANG_PTR num_bytes_in = (DCLANG_PTR)POP;
            buf = (char *)(DCLANG_PTR)POP;
            num_bytes = fread(buf, 1, num_bytes_in, file);
            // update print safety:
            if ((DCLANG_PTR)buf < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = (DCLANG_PTR)buf;
            }
            if ((DCLANG_PTR)buf + num_bytes + 1 > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = (DCLANG_PTR)buf + num_bytes + 1;
            }
            // push the number of bytes read
            push((DCLANG_LONG)num_bytes);
            NEXT;
        OP_FILEREADLINE:
            if (data_stack_ptr < 1)
            {
                printf("Stack underflow!\n");
                printf("freadline needs <file_pointer> on the stack\n");
                return;
            }
            file = (FILE *)(DCLANG_PTR)POP;
            num_bytes = getline(&linebuf, &linelen, file);
            // update print safety:
            if ((DCLANG_PTR)linebuf < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = (DCLANG_PTR)linebuf;
            }
            if ((DCLANG_PTR)linebuf + num_bytes + 1 > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = (DCLANG_PTR)linebuf + num_bytes + 1;
            }
            // push the address of our new string and length
            push((DCLANG_PTR)linebuf);
            // push the number of bytes read
            push((DCLANG_LONG)num_bytes);
            NEXT;
        OP_FILEREADALL:
            if (data_stack_ptr < 1)
            {
                printf("Stack underflow!\n");
                printf("freadall needs <file_pointer> on the stack\n");
                return;
            }
            DCLANG_PTR chr_cnt = 0;
            DCLANG_PTR req_bufsize = 64;
            DCLANG_LONG ch;
            char *allbuf = (char *) dclang_malloc(req_bufsize);
            memset(allbuf, 0, req_bufsize);
            file = (FILE *)(DCLANG_PTR)POP;
            while ((ch = fgetc(file)) != EOF)
            {
                chr_cnt += 1;
                if (chr_cnt >= req_bufsize)
                {
                    size_t old_req_bufsize = req_bufsize;
                    req_bufsize *= 2;
                    allbuf = (char *) dclang_realloc(allbuf, old_req_bufsize, req_bufsize);
                }
                memset(allbuf + chr_cnt - 1, ch, 1);
            }
            memset(allbuf + chr_cnt, 0, 1);
            // update print safety:
            if ((DCLANG_PTR)allbuf < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = (DCLANG_PTR)allbuf;
            }
            if ((DCLANG_PTR)allbuf + chr_cnt + 1 > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = (DCLANG_PTR)allbuf + chr_cnt + 1;
            }
            // push the address of our new string and length
            push((DCLANG_PTR)allbuf);
            // push the number of bytes read
            push((DCLANG_LONG)chr_cnt);
            NEXT;
        OP_FILESEEK:
            if (data_stack_ptr < 3)
            {
                printf("Stack underflow!\n");
                printf("fseek needs <file_pointer> <offset> <whence> on the stack\n");
                printf("Whence must be 0 (SEEK_SET), 1 (SEEK_CUR), or 2 (SEEK_END).\n");
                return;
            }
            DCLANG_PTR whence = (DCLANG_PTR)POP;
            if (!(whence >= 0 && whence <= 2))
            {
                printf("Whence parameter must be between 0 and 2 inclusive!\n");
                return;
            }
            DCLANG_LONG offset = (DCLANG_LONG)POP;
            file = (FILE *)(DCLANG_PTR)POP;
            fseek(file, offset, whence);
            NEXT;
        OP_FILETELL:
            if (data_stack_ptr < 1)
            {
                printf("Stack underflow!\n");
                printf("ftell needs a <file_pointer> on the stack\n");
                return;
            }
            file = (FILE *)(DCLANG_PTR)POP;
            DCLANG_PTR mylen = ftell(file);
            push((DCLANG_PTR)mylen);
            NEXT;
        OP_FILEWRITE:
            if (data_stack_ptr < 3)
            {
                printf("fwrite -- needs <string-address> <num_of_bytes> <file_pointer> on the stack\n");
                return;
            }
            file = (FILE *)(DCLANG_PTR)POP;
            num_bytes = (DCLANG_PTR)POP;
            str = (char *)(DCLANG_PTR)POP;
            result = fwrite(str, 1, num_bytes, file);
            push(result);
            NEXT;
        OP_FILEFLUSH:
            if (data_stack_ptr < 1)
            {
                printf("fflush -- needs <file_pointer> on the stack\n");
                return;
            }
            file = (FILE *)(DCLANG_PTR)POP;
            fflush(file);
            NEXT;
        OP_REDIRECT:
            if (data_stack_ptr < 1) {
                printf("redirect -- stack underflow; needs an <output-file-pointer> on the stack\n");
                return;
            }
            ofp = (FILE *)(DCLANG_PTR)POP;
            NEXT;
        OP_SETERR:
            ofp = stderr;
            NEXT;
        OP_SETOUT:
            ofp = stdout;
            NEXT;
        OP_FLUSH:
            fflush(ofp);
            NEXT;
        OP_OPEN:
            if (data_stack_ptr < 2)
            {
                printf("Stack_underflow!\n");
                printf("open -- needs <filestr> <flagint> on the stack\n");
                return;
            }
            DCLANG_PTR flagint = (DCLANG_PTR)POP;
            path = (char *)(DCLANG_PTR)POP;
            fd = open(path, flagint);
            push((DCLANG_PTR)fd);
            NEXT;
        OP_READ:
            if (data_stack_ptr < 1)
            {
                printf("Stack_underflow!\n");
                printf("read -- needs <file_pointer> <buffer-pointer> <num_bytes> on the stack\n");
                return;
            }
            num_bytes = (DCLANG_PTR)POP;
            buf = (void *)(DCLANG_PTR)POP;
            fd = (int) POP;
            result = read(fd, buf, num_bytes);
            push(result);
            NEXT;
        OP_WRITE:
            if (data_stack_ptr < 3)
            {
                printf("Stack_underflow!\n");
                printf("write needs <file_pointer> <buffer-pointer> <num_bytes> on the stack\n");
                return;
            }
            num_bytes = (DCLANG_PTR)POP;
            buf = (void *)(DCLANG_PTR)POP;
            fd = (int) POP;
            result = write(fd, buf, num_bytes);
            push(result);
            NEXT;
        OP_CLOSE:
            if (data_stack_ptr < 1)
            {
                printf("Stack_underflow!\n");
                printf("close -- needs <file_pointer> on the stack\n");
                return;
            }
            int fp = (int) POP;
            result = close(fp);
            push(result);
            NEXT;
        OP_TCPLISTEN:
            // Sets up a new listening TCP socket 'object' for listening
            // and returns its address onto the stack
            if (data_stack_ptr < 1) {
                printf("tcplisten -- need <port_number> on the\n");
                return;
            }
            sockfd = socket(AF_INET, SOCK_STREAM, 0);
            const int enable = 1;
            setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, (const char*)&enable, sizeof(DCLANG_INT));
            if (sockfd < 0) {
               perror("tcplisten -- ERROR opening socket.");
            }
            bzero((char *) &serv_addr, sizeof(serv_addr));
            portno = (DCLANG_INT)POP;
            serv_addr.sin_family = AF_INET;
            serv_addr.sin_addr.s_addr = INADDR_ANY;
            serv_addr.sin_port = htons(portno);
            if (bind(sockfd, (struct sockaddr *) &serv_addr,
                  sizeof(serv_addr)) < 0)
                  perror("ERROR on binding");
            listen(sockfd, 5);
            push((DCLANG_INT)sockfd);
            NEXT;
        OP_TCPACCEPT:
            // Take a given tcplisten-ready socket object and actually make it
            // accept a connection. Returns a handle to the established connection.
            // Can be used inside a loop as a basis for a "multi-connection handling"
            // forking server via `fork`.
            if (data_stack_ptr < 1) {
                printf("tcpaccept -- need <socket> on the stack");
                return;
            }
            DCLANG_UINT clilen = sizeof(cli_addr);
            sockfd = (DCLANG_INT)POP;
            DCLANG_INT newsockfd = accept(sockfd, (struct sockaddr *) &cli_addr, &clilen);
            if (newsockfd < 0) perror("tcpaccept -- ERROR on accept step!");
            push((DCLANG_INT)newsockfd);
            NEXT;
        OP_TCPCONNECT:
            // A tcp client word. This can reach out to a pre-established tcp server
            // already set up with the above words.
            if (data_stack_ptr < 2) {
                printf("tcpconnect -- need <host> <port> on the stack");
                return;
            }
            sockfd = socket(AF_INET, SOCK_STREAM, 0);
            if (sockfd < 0) perror("tcpconnect -- ERROR opening socket");
            portno = (DCLANG_INT)POP;
            struct sockaddr_in host_addr;
            host = (char *) (DCLANG_PTR)POP;
            server = gethostbyname(host);
            if (server == NULL) {
                fprintf(stderr, "tcpconnect -- ERROR, no such host\n");
                exit(0);
            }
            bzero((char *) &host_addr, sizeof(host_addr));
            host_addr.sin_family = AF_INET;
            bcopy((char *)server->h_addr, (char *)&host_addr.sin_addr.s_addr, server->h_length);
            host_addr.sin_port = htons(portno);
            if (connect(sockfd, (struct sockaddr *)&host_addr, sizeof(host_addr)) < 0)
                perror("tcpconnect -- ERROR connecting");
            push((DCLANG_INT)sockfd);
            NEXT;
        OP_UDPSOCKET:
            sockfd = socket(AF_INET, SOCK_DGRAM, 0);
            if (sockfd < 0) {
                perror("udpsocket -- socket");
                push((DCLANG_INT)-1);
                NEXT;
            }
            push((DCLANG_INT)sockfd);
            NEXT;
        OP_UDPBIND:
        OP_UDPBIND_ANY:
            if (data_stack_ptr < 2) {
                printf("udpbind -- need <socket> <port> on the stack\n");
                return;
            }
            portno = (DCLANG_INT)POP;
            sockfd = (DCLANG_INT)POP;
            if (sockfd < 0 || portno < 0 || portno > 65535) {
                printf("udpbind -- invalid socket or port\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            {
                struct sockaddr_in addr;
                memset(&addr, 0, sizeof(addr));

                addr.sin_family = AF_INET;
                addr.sin_addr.s_addr = htonl(prog[iptr].opcode == OP_UDPBIND_ANY ? INADDR_ANY : INADDR_LOOPBACK);
                addr.sin_port = htons((uint16_t)portno);

                if (bind(sockfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
                    perror("udpbind -- bind");
                    push((DCLANG_INT)-1);
                    NEXT;
                }
            }
            push((DCLANG_INT)0);
            NEXT;
        OP_UDPCONNECT:
            if (data_stack_ptr < 3) {
                printf("udpconnect -- need <socket> <host> <port> on the stack\n");
                return;
            }
            portno = (DCLANG_INT)POP;
            host = (char *)(DCLANG_PTR)POP;
            sockfd = (DCLANG_INT)POP;
            if (sockfd < 0) {
                printf("udpconnect -- invalid socket\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            if ((DCLANG_PTR)host < MIN_STR || (DCLANG_PTR)host > MAX_STR) {
                printf("udpconnect -- invalid host address\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            if (portno < 0 || portno > 65535) {
                printf("udpconnect -- invalid port\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            {
                char portstr[16];
                struct addrinfo hints;
                struct addrinfo *res = NULL;
                struct addrinfo *rp = NULL;
                int gai_result;
                int ok = 0;
                snprintf(portstr, sizeof(portstr), "%d", (int)portno);
                memset(&hints, 0, sizeof(hints));
                hints.ai_family = AF_INET;        /* IPv4 only */
                hints.ai_socktype = SOCK_DGRAM;
                hints.ai_protocol = IPPROTO_UDP;
                gai_result = getaddrinfo(host, portstr, &hints, &res);
                if (gai_result != 0) {
                    fprintf(stderr,
                            "udpconnect -- getaddrinfo: %s\n",
                            gai_strerror(gai_result));
                    push((DCLANG_INT)-1);
                    NEXT;
                }
                for (rp = res; rp != NULL; rp = rp->ai_next) {
                    if (connect(sockfd, rp->ai_addr, rp->ai_addrlen) == 0) {
                        ok = 1;
                        break;
                    }
                }
                freeaddrinfo(res);
                if (!ok) {
                    perror("udpconnect -- connect");
                    push((DCLANG_INT)-1);
                    NEXT;
                }
            }
            push((DCLANG_INT)0);
            NEXT;
        OP_UDPSEND:
            if (data_stack_ptr < 3) {
                printf("udpsend -- need <socket> <buffer> <num_bytes> on the stack\n");
                return;
            }
            DCLANG_INT num_bytes = (DCLANG_INT)POP;
            buf = (char *)(DCLANG_PTR)POP;
            sockfd = (DCLANG_INT)POP;
            if (sockfd < 0 || num_bytes < 0) {
                printf("udpsend -- invalid socket or num_bytes\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            if ((DCLANG_PTR)buf < MIN_STR || (DCLANG_PTR)buf > MAX_STR) {
                printf("udpsend -- invalid buffer address\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            result = send(sockfd, buf, (size_t)num_bytes, 0);
            if (result < 0) {
                perror("udpsend -- send");
                push((DCLANG_INT)-1);
                NEXT;
            }
            push((DCLANG_INT)result);
            NEXT;
        OP_UDPRECV:
            if (data_stack_ptr < 4) {
                printf("udprecv -- need <socket> <timeout_ms> <max_bytes> <buffer> on the stack\n");
                return;
            }
            buf = (char *)(DCLANG_PTR)POP;
            DCLANG_INT max_bytes = (DCLANG_INT)POP;
            DCLANG_INT timeout_ms = (DCLANG_INT)POP;
            sockfd = (DCLANG_INT)POP;
            if (sockfd < 0 || max_bytes <= 0) {
                printf("udprecv -- invalid socket or max_bytes\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            if ((DCLANG_PTR)buf < MIN_STR || (DCLANG_PTR)buf > MAX_STR) {
                printf("udprecv -- invalid buffer address\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            {
                fd_set readfds;
                int sel_result;
                FD_ZERO(&readfds);
                FD_SET(sockfd, &readfds);
                if (timeout_ms < 0) {
                    sel_result = select(sockfd + 1, &readfds, NULL, NULL, NULL);
                } else {
                    struct timeval tv;
                    tv.tv_sec = timeout_ms / 1000;
                    tv.tv_usec = (timeout_ms % 1000) * 1000;
                    sel_result = select(sockfd + 1, &readfds, NULL, NULL, &tv);
                }
                if (sel_result < 0) {
                    perror("udprecv -- select");
                    push((DCLANG_INT)-1);
                    NEXT;
                }
                if (sel_result == 0) {
                    push((DCLANG_INT)0);
                    NEXT;
                }
            }
            {
                struct sockaddr_in peer_addr;
                socklen_t peer_len = sizeof(peer_addr);
                memset(&peer_addr, 0, sizeof(peer_addr));
                result = recvfrom(
                    sockfd,
                    buf,
                    (size_t)max_bytes,
                    0,
                    (struct sockaddr *)&peer_addr,
                    &peer_len
                );
            }
            if (result < 0) {
                perror("udprecv -- recvfrom");
                push((DCLANG_INT)-1);
                NEXT;
            }
            push((DCLANG_INT)result);
            NEXT;
        OP_UDPCLOSE:
            if (data_stack_ptr < 1) {
                printf("udpclose -- need <socket> on the stack\n");
                return;
            }
            sockfd = (DCLANG_INT)POP;
            if (sockfd < 0) {
                printf("udpclose -- invalid socket\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            if (close(sockfd) < 0) {
                perror("udpclose -- close");
                push((DCLANG_INT)-1);
                NEXT;
            }
            push((DCLANG_INT)0);
            NEXT;
        OP_BLOCKSIGINT:
            sigemptyset(&block_sigint);
            sigaddset(&block_sigint, SIGINT);
            sigprocmask(SIG_BLOCK, &block_sigint, NULL);
            NEXT;
        OP_UNBLOCKSIGINT:
            sigprocmask(SIG_UNBLOCK, &block_sigint, NULL);
            NEXT;
        OP_FORK:
            // This word mainly exists so that a multi-client capable tcp/web server
            // can be had. It is assumed that the return value will be caught, inspected,
            // and handled by the caller, so this is really quite a simple c->dclang mapping.
            // TODO: a future enhancement might be to have a counting system in place for
            // avoiding fork-bomb DoS attacks. So, the introspection of a connection limit
            // before granting a new `fork`.
            push((DCLANG_INT)fork());
            NEXT;
        OP_EXIT:
            if (data_stack_ptr < 1) {
                printf("exit -- stack underflow; need an <integer_exit_code> on the stack");
                return;
            }
            DCLANG_INT code = (DCLANG_INT)POP;
            exit(code);
            NEXT;
        OP_SHOWPRIMITIVES:
            show_primitives();
            NEXT;
        OP_SHOWWORDS:
            for (int x=0; x < num_user_words; x++) {
                printf("Word %i: %s @ %li\n", x, user_words[x].name,\
                                                 user_words[x].word_start);
            }
            NEXT;
        OP_SHOWCONSTS:
            for (int x=0; x < const_idx; x++) {
                printf("Constant %i: %s ==> %.19g\n", x, const_keys[x], const_vals[x]);
            }
            NEXT;
        OP_SHOWVARS:
            for (int x=0; x < var_map_idx; x++) {
                printf("Variable %i: %s @ %li\n", x, var_keys[x], var_vals[x]);
            }
            NEXT;
        OP_EXEC:
            execfunc();
            NEXT;
        OP_INPUT:
            setinput(stdin);
            char input_ch;
            // get a starting marker for length
            unsigned long string_start = input_here;
            // bypass leading whitespace
            do {
                if((input_ch = fgetc(ifp)) == EOF) {
                    exit(0);
                }
            } while(isspace(input_ch));
            while (! strchr("\n", input_ch)) {
                if (strchr("\\", input_ch)) {
                    // consume an extra char due to backslash
                    if ((input_ch = fgetc(ifp)) == EOF) exit(0);
                    // backspace
                    if (strchr("b", input_ch)) {
                        input_ch = 8;
                    }
                    if (strchr("n", input_ch)) {
                        input_ch = 10;
                    }
                    if (strchr("t", input_ch)) {
                        input_ch = 9;
                    }
                }
                input_pad[input_here++] = input_ch;
                if ((input_ch = getchar()) == EOF) exit(0);
            }
            DCLANG_PTR string_addr = (DCLANG_PTR)string_start;
            DCLANG_PTR string_size = (DCLANG_PTR)(input_here - string_start);
            char *string_dest = dclang_malloc(string_size + 1);
            char nullstr[] = "\0";
            memcpy(string_dest, (char *)((DCLANG_PTR)&input_pad[0] + string_addr), string_size);
            str_ptr_addr = (DCLANG_PTR)string_dest;
            if (str_ptr_addr < MIN_STR || MIN_STR == 0) {
                MIN_STR = str_ptr_addr;
            }
            if (str_ptr_addr + string_size + 1 > MAX_STR || MAX_STR == 0) {
                MAX_STR = str_ptr_addr + string_size + 1;
            }
            push(str_ptr_addr);
            revertinput();
            NEXT;
        _OP_REGCOMP:
            if (data_stack_ptr < 2)
            {
                printf("regcomp -- stack underflow: need <pattern> <regex_flags> on the stack!\n");
                return;
            }
            // Pop the regex pattern from the stack
            regex_flags = (DCLANG_INT)POP;
            DCLANG_PTR pattern_ptr_addr = (DCLANG_PTR)POP;
            if (pattern_ptr_addr < MIN_STR || pattern_ptr_addr > MAX_STR)
            {
                perror("regcomp -- Pattern address out-of-range.\n");
                push((DCLANG_LONG)-1);
                return;
            }
            char *pattern = (char *)pattern_ptr_addr;
            // Compile the regex pattern
            regex = (regex_t *)dclang_malloc(sizeof(regex_t));
            // lib/regex.dc uses fixed portable cflags (1 extended, 2 icase, 4 newline);
            // the native REG_* values differ between libcs (e.g. macOS REG_NEWLINE is 8, REG_NOSUB is 4)
            int native_cflags = ((regex_flags & 1) ? REG_EXTENDED : 0)
                              | ((regex_flags & 2) ? REG_ICASE : 0)
                              | ((regex_flags & 4) ? REG_NEWLINE : 0);
#ifdef REG_ENHANCED
            // macOS: needed for non-greedy operators such as `*?`, which glibc accepts by default
            native_cflags |= REG_ENHANCED;
#endif
            if (regcomp(regex, pattern, native_cflags)!= 0)
            {
                perror("_regcomp -- Error compiling regex pattern\n");
                dclang_free(regex);
                push((DCLANG_LONG)-1);
                return;
            }
            // Push the compiled regex object pointer onto the stack
            push((DCLANG_PTR)regex);
            NEXT;
        _OP_REGEXEC:
            if (data_stack_ptr < 3)
            {
                printf("_regexec -- stack underflow; need <regexobj> <string_to_search> <regex_flags> on the stack!\n");
                return;
            }
            // Pop the input string and the compiled regex object from the stack
            regex_flags = (DCLANG_INT)POP;
            DCLANG_PTR input_str_ptr_addr = (DCLANG_PTR)POP;
            DCLANG_PTR regex_obj_PTR = (DCLANG_PTR)POP;
            if (regex_obj_PTR < 0)
            {
                perror("_regexec -- Invalid regex object.\n");
                push((DCLANG_LONG)-1);
                return;
            }
            if (input_str_ptr_addr < MIN_STR || input_str_ptr_addr > MAX_STR)
            {
                perror("_regexec -- Invalid string address for input string.\n");
                push((DCLANG_LONG)-1);
                return;
            }
            regex = (regex_t *)regex_obj_PTR;
            char *input_str = (char *)input_str_ptr_addr;
            // Execute the regex matching
            regmatch_t *match = (regmatch_t *)dclang_malloc(10 * sizeof(regmatch_t));
            if (regexec(regex, input_str, 10, match, (DCLANG_INT)regex_flags) == 0)
            {
                // If a match is found, push the match object onto the stack
                push((DCLANG_PTR)match);
            }
            else
            {
                // No match found, push -1 to indicate failure
                push((DCLANG_LONG)-1);
            }
            NEXT;
        _OP_REGREAD:
            if (data_stack_ptr < 2)
            {
                printf("regread -- stack underflow; need <regexec_result> <match_index> on the stack! \n");
                printf("regread will return a start and end index relative to the original searched string. \n");
                printf("If the user actually wants that substring, it makes sense to have saved the original \n");
                printf("string, and put the results of regread at the top of stack, then call `strslice`,\n");
                printf("which needs to be imported from the 'string' module.\n");
                return;
            }
            DCLANG_LONG index = (DCLANG_LONG)POP;
            DCLANG_PTR regmatch_pnt = (DCLANG_PTR)POP;
            if ((DCLANG_LONG)regmatch_pnt > 0) {
                regmatch_t *match = (regmatch_t *)regmatch_pnt;
                push((DCLANG_LONG)(match[index].rm_so));
                push((DCLANG_LONG)(match[index].rm_eo));
            } else {
                push((DCLANG_LONG)-1);
                push((DCLANG_LONG)-1);
            }
            NEXT;
        _OP_SQLITEOPEN: ;
            const char* db_path = (const char*)(DCLANG_PTR)POP;
            rc = sqlite3_open(db_path, &db);
            if (rc != SQLITE_OK) {
                printf("SQLite3 error: %s\n", sqlite3_errmsg(db));
                return;
            }
            push((DCLANG_PTR)db);
            NEXT;
        _OP_SQLITEPREPARE:
            sql = (char *)(DCLANG_PTR)POP;
            db = (sqlite3 *)(DCLANG_PTR)POP;
            const char *sql_const = (const char *) sql;
            rc = sqlite3_prepare_v2(db, sql_const, -1, &stmt, NULL);
            if (rc != SQLITE_OK) {
                printf("SQLite3 error: %s\n", sqlite3_errmsg(db));
                return;
            }
            push((DCLANG_PTR)stmt);
            NEXT;
        _OP_SQLITESTEP:
            stmt = (sqlite3_stmt *)(DCLANG_PTR)POP;
            rc = sqlite3_step(stmt);
            if (rc != SQLITE_DONE && rc != SQLITE_ROW) {
                printf("SQLite3 error: %s\n", sqlite3_errmsg(sqlite3_db_handle(stmt)));
                return;
            }
            push((DCLANG_PTR)rc);
            NEXT;
        _OP_SQLITECOLUMN: ;
            int col_index = (int)POP;
            stmt = (sqlite3_stmt *)(DCLANG_PTR)POP;
            // Get the number of columns in the result set
            int col_count = sqlite3_column_count(stmt);
            // Check if the column index is within a valid range
            if (col_index < 0 || col_index >= col_count) {
                printf("Column index out of bounds! ");
                return;
            }
            char *text = sqlite3_column_text(stmt, col_index);
            DCLANG_PTR text_ptr = (DCLANG_PTR)text;
            int charsize = strlen(text);
            // update print safety:
            if (text_ptr < MIN_STR || MIN_STR == 0)
            {
                MIN_STR = text_ptr;
            }
            if (text_ptr + charsize + 1 > MAX_STR || MAX_STR == 0)
            {
                MAX_STR = text_ptr + charsize + 1;
            }
            push(text_ptr);
            NEXT;
        _OP_SQLITEFINALIZE:
            stmt = (sqlite3_stmt *)(DCLANG_PTR)POP;
            rc = sqlite3_finalize(stmt);
            if (rc != SQLITE_OK) {
                printf("SQLite3 error: %s\n", sqlite3_errmsg(sqlite3_db_handle(stmt)));
                return;
            }
            NEXT;
        _OP_SQLITEEXEC: ;
            char *zErrMsg = 0;
            sql = (char *)(DCLANG_PTR)POP;
            db = (sqlite3 *)(DCLANG_PTR)POP;
            rc = sqlite3_exec(db, sql, __sqlcallback, 0, &zErrMsg);
            if(rc != SQLITE_OK) {
              fprintf(stderr, "SQL error: %s\n", zErrMsg);
              sqlite3_free(zErrMsg);
            }
            NEXT;
        _OP_SQLITECLOSE:
            db = (sqlite3 *)(DCLANG_PTR)POP;
            rc = sqlite3_close(db);
            if (rc != SQLITE_OK) {
                printf("SQLite3 error: %s\n", sqlite3_errmsg(db));
                return;
            }
            NEXT;
        _OP_PM_LIST:
            if (!dclang_midi_initialize())
                NEXT;
            // list midi_device information
            int default_in = Pm_GetDefaultInputDeviceID();
            int default_out = Pm_GetDefaultOutputDeviceID();
            for (int i = 0; i < Pm_CountDevices(); i++) {
                char *deflt;
                const PmDeviceInfo *info = Pm_GetDeviceInfo(i);
                fprintf(stderr, "%d: %s, %s", i, info->interf, info->name);
                if (info->input) {
                    deflt = (i == default_in ? "default " : "");
                    fprintf(stderr, " (%sinput)", deflt);
                }
                if (info->output) {
                    deflt = (i == default_out ? "default " : "");
                    fprintf(stderr, " (%soutput)", deflt);
                }
                fprintf(stderr, "\n");
            }
            NEXT;
        _OP_PM_OPENOUT:
            if (!dclang_midi_initialize())
                NEXT;
            DCLANG_INT midi_out_device = (DCLANG_LONG)POP;
            int midi_device_count = Pm_CountDevices();
            const PmDeviceInfo *midi_out_info =
                midi_out_device >= 0 && midi_out_device < midi_device_count
                    ? Pm_GetDeviceInfo(midi_out_device) : NULL;
            if (!midi_out_info || !midi_out_info->output) {
                fprintf(stderr,
                        "Cannot open MIDI output %d: %d device(s) available and ID is not an output.\n",
                        midi_out_device, midi_device_count);
                midi_out_stream = NULL;
                NEXT;
            }
            PmError output_status = Pm_OpenOutput(&midi_out_stream,
                midi_out_device, NULL, 0, NULL, NULL, 0);
            if (output_status < 0) {
                midi_out_stream = NULL;
                fprintf(stderr, "Error opening MIDI output %d: %s (%d)\n",
                        midi_out_device, Pm_GetErrorText(output_status),
                        output_status);
            }
            NEXT;
        _OP_PM_WS:
            midi_data2 = (DCLANG_LONG)POP;
            midi_data1 = (DCLANG_LONG)POP;
            midi_status = (DCLANG_LONG)POP;
            if (!midi_out_stream) {
                fprintf(stderr, "MIDI output is not open.\n");
                NEXT;
            }
            PmError write_status = Pm_WriteShort(
                midi_out_stream,
                TIME_PROC(TIME_INFO),
                Pm_Message(midi_status, midi_data1, midi_data2)
            );
            if (write_status < 0)
                dclang_midi_report_write_error(write_status);
            NEXT;
        _OP_PM_WSR:
            midi_status = (DCLANG_LONG)POP;
            midi_data1 = (DCLANG_LONG)POP;
            midi_data2 = (DCLANG_LONG)POP;
            if (!midi_out_stream) {
                fprintf(stderr, "MIDI output is not open.\n");
                NEXT;
            }
            PmError reverse_write_status = Pm_WriteShort(
                midi_out_stream,
                0,
                Pm_Message(midi_status, midi_data1, midi_data2)
            );
            if (reverse_write_status < 0)
                dclang_midi_report_write_error(reverse_write_status);
            NEXT;
        _OP_PM_OPENIN:
            if (!dclang_midi_initialize())
                NEXT;
            DCLANG_INT midi_in_device = (DCLANG_LONG)POP;
            int midi_input_device_count = Pm_CountDevices();
            const PmDeviceInfo *midi_in_info =
                midi_in_device >= 0 && midi_in_device < midi_input_device_count
                    ? Pm_GetDeviceInfo(midi_in_device) : NULL;
            if (!midi_in_info || !midi_in_info->input) {
                fprintf(stderr,
                        "Cannot open MIDI input %d: %d device(s) available and ID is not an input.\n",
                        midi_in_device, midi_input_device_count);
                midi_in_stream = NULL;
                NEXT;
            }
            PmError open_status;
            open_status = Pm_OpenInput(&midi_in_stream, midi_in_device, NULL, 64, NULL, NULL);
            if (open_status < 0) {
                midi_in_stream = NULL;
                fprintf(stderr, "Error opening MIDI input %d: %s (%d)\n",
                        midi_in_device, Pm_GetErrorText(open_status), open_status);
                NEXT;
            }
            PmError filter_status = Pm_SetFilter(midi_in_stream,
                                                  PM_FILT_ACTIVE | PM_FILT_SYSEX);
            if (filter_status < 0)
                fprintf(stderr, "Error setting MIDI input filter: %s (%d)\n",
                        Pm_GetErrorText(filter_status), filter_status);
            NEXT;
        _OP_PM_READ: ;
            PmError event_status;
            PmEvent event[1];
            event_status = midi_in_stream ? Pm_Read(midi_in_stream, event, 1)
                                          : pmBadPtr;
            //if (event_status < 0) fprintf(stderr, "Error receiving MIDI event: %i\n", event_status);
            if (event_status > 0) {
                push((DCLANG_LONG)Pm_MessageData2(event[0].message));
                push((DCLANG_LONG)Pm_MessageData1(event[0].message));
                push((DCLANG_LONG)Pm_MessageStatus(event[0].message));
            } else {
                // Nothing there, or read error, push -1
                push((DCLANG_LONG)-1);
                push((DCLANG_LONG)-1);
                push((DCLANG_LONG)event_status);
            }
            NEXT;
        _OP_PM_CLOSE:
            if (midi_out_stream) Pm_Close(midi_out_stream);
            if (midi_in_stream)  Pm_Close(midi_in_stream);
            midi_out_stream = NULL;
            midi_in_stream = NULL;
            printf("Portmidi ports closed.\n");
            NEXT;
        _OP_PM_TERMINATE:
            if (midi_initialized)
                Pm_Terminate();
            midi_initialized = 0;
            midi_initialize_status = pmNoError;
            printf("Portmidi process terminated.\n");
            NEXT;
        _OP_OSC_PUT_STR:
            if (data_stack_ptr < 3) {
                printf("_osc_put_str -- need <buffer> <len> <string> on the stack\n");
                return;
            }
            oscstr = (char *)(DCLANG_PTR)POP;
            osclen = (DCLANG_INT)POP;
            oscbuf = (unsigned char *)(DCLANG_PTR)POP;
            if ((DCLANG_PTR)oscbuf < MIN_STR || (DCLANG_PTR)oscbuf > MAX_STR ||
                (DCLANG_PTR)oscstr < MIN_STR || (DCLANG_PTR)oscstr > MAX_STR ||
                osclen < 0) {
                printf("_osc_put_str -- invalid argument\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            size_t slen = strlen(oscstr);
            size_t total = slen + 1;          /* include NUL */
            size_t padded = (total + 3) & ~3; /* OSC 4-byte alignment */
            memcpy(oscbuf + osclen, oscstr, slen);
            memset(oscbuf + osclen + slen, 0, padded - slen);
            push((DCLANG_INT)(osclen + padded));
            NEXT;
        _OP_OSC_PUT_I32:
            if (data_stack_ptr < 3) {
                printf("_osc_put_i32 -- need <buffer> <len> <int> on the stack\n");
                return;
            }
            oscval_i = (DCLANG_INT)POP;
            osclen = (DCLANG_INT)POP;
            oscbuf = (unsigned char *)(DCLANG_PTR)POP;
            if ((DCLANG_PTR)oscbuf < MIN_STR || (DCLANG_PTR)oscbuf > MAX_STR || osclen < 0) {
                printf("_osc_put_i32 -- invalid argument\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            int32_t i = (int32_t)oscval_i;
            uint32_t net = htonl((uint32_t)i);
            memcpy(oscbuf + osclen, &net, sizeof(net));
            push((DCLANG_INT)(osclen + 4));
            NEXT;
        _OP_OSC_PUT_F32:
            if (data_stack_ptr < 3) {
                printf("_osc_put_f32 -- need <buffer> <len> <float> on the stack\n");
                return;
            }
            oscval_f = dclang_cell_to_float(POP);
            osclen = (DCLANG_INT)POP;
            oscbuf = (unsigned char *)(DCLANG_PTR)POP;
            if ((DCLANG_PTR)oscbuf < MIN_STR || (DCLANG_PTR)oscbuf > MAX_STR || osclen < 0) {
                printf("_osc_put_f32 -- invalid argument\n");
                push((DCLANG_INT)-1);
                NEXT;
            }
            float f = (float)oscval_f;
            uint32_t bits;
            memcpy(&bits, &f, sizeof(bits));
            bits = htonl(bits);
            memcpy(oscbuf + osclen, &bits, sizeof(bits));
            push((DCLANG_INT)(osclen + 4));
            NEXT;
        _OP_OSC_GET_STR: {
            if (data_stack_ptr < 3) {
                printf("_osc_get_str -- stack underflow\n");
                return;
            }
            DCLANG_LONG offset = (DCLANG_LONG)POP;
            DCLANG_LONG len = (DCLANG_LONG)POP;
            unsigned char *buf =
                (unsigned char *)(DCLANG_PTR)POP;
            if ((DCLANG_PTR)buf < MIN_STR ||
                (DCLANG_PTR)buf > MAX_STR ||
                !osc_field_ok(len, offset, 1)) {
                push(0);
                push(-1);
                NEXT;
            }
            /* Search only within the received packet. */
            size_t remaining = (size_t)(len - offset);
            unsigned char *end =
                memchr(buf + offset, '\0', remaining);
            if (!end) {
                push(0);
                push(-1);
                NEXT;
            }
            size_t strbytes =
                (size_t)(end - (buf + offset)) + 1;
            /* Avoid overflow when rounding up. */
            if (strbytes > remaining ||
                strbytes > SIZE_MAX - 3) {
                push(0);
                push(-1);
                NEXT;
            }
            size_t padded = (strbytes + 3) & ~(size_t)3;
            if (padded > remaining) {
                push(0);
                push(-1);
                NEXT;
            }
            /* Return pointer into original buffer. */
            push((DCLANG_PTR)(buf + offset));
            push((DCLANG_LONG)(offset + padded));
            NEXT;
        }
        _OP_OSC_GET_I32: {
            if (data_stack_ptr < 3) {
                printf("_osc_get_i32 -- stack underflow\n");
                return;
            }
            DCLANG_LONG offset = (DCLANG_LONG)POP;
            DCLANG_LONG len = (DCLANG_LONG)POP;
            unsigned char *buf =
                (unsigned char *)(DCLANG_PTR)POP;
            if ((DCLANG_PTR)buf < MIN_STR ||
                (DCLANG_PTR)buf > MAX_STR ||
                !osc_field_ok(len, offset, 4)) {
                push(0);
                push(-1);
                NEXT;
            }
            uint32_t net;
            memcpy(&net, buf + offset, sizeof(net));
            uint32_t host = ntohl(net);
            int32_t value;
            memcpy(&value, &host, sizeof(value));
            push((DCLANG_LONG)value);
            push(offset + 4);
            NEXT;
        }
        _OP_OSC_GET_F32: {
            if (data_stack_ptr < 3) {
                printf("_osc_get_f32 -- stack underflow\n");
                return;
            }
            DCLANG_LONG offset = (DCLANG_LONG)POP;
            DCLANG_LONG len = (DCLANG_LONG)POP;
            unsigned char *buf =
                (unsigned char *)(DCLANG_PTR)POP;
            if ((DCLANG_PTR)buf < MIN_STR ||
                (DCLANG_PTR)buf > MAX_STR ||
                !osc_field_ok(len, offset, 4)) {
                push(0);
                push(-1);
                NEXT;
            }
            uint32_t net;
            memcpy(&net, buf + offset, sizeof(net));
            uint32_t bits = ntohl(net);
            float value;
            memcpy(&value, &bits, sizeof(value));
            push(dclang_float_to_cell((DCLANG_FLT)value));
            push(offset + 4);
            NEXT;
        }
    }
}

DCLANG_LONG dclang_findword(const char *word) {
    for (DCLANG_LONG x = num_user_words - 1; x > -1 ; x--) {
        if (strcmp(user_words[x].name, word) == 0) {
            return user_words[x].word_start;
        }
    }
    return -1;
}

void dclang_callword(DCLANG_PTR where) {
    locals_base_idx += NUMLOCALS;
    // mark where we are for restoration later
    return_stack[return_stack_ptr++] = iptr;
    // set word target; execute word target
    iptr = where;
    dclang_execute();
}

///////////////////////////////////////////
// PRIMITIVES REGISTRATION (AKA opcodes) //
///////////////////////////////////////////

void add_primitive(char *name, char *category, int opcode) {
    primitives_idx += 1;
    (primitives + primitives_idx)->name = name;
    (primitives + primitives_idx)->opcode = opcode;
    (primitives + primitives_idx)->category = category;
};

void add_all_primitives() {
    primitives = (struct primitive *)dclang_malloc(MAX_OPCODES*sizeof(primitive));
    // stack manipulation
    add_primitive("drop", "Stack Ops", OP_DROP);
    add_primitive("dup", "Stack Ops", OP_DUP);
    add_primitive("over", "Stack Ops", OP_OVER);
    add_primitive("pick", "Stack Ops", OP_PICK);
    add_primitive("swap", "Stack Ops", OP_SWAP);
    add_primitive("2drop", "Stack Ops", OP_DROP2);
    add_primitive("2dup", "Stack Ops", OP_DUP2);
    add_primitive("2over", "Stack Ops", OP_OVER2);
    add_primitive("depth", "Stack Ops", OP_DEPTH);
    add_primitive("clear", "Stack Ops", OP_CLEAR);
    add_primitive("inc", "Stack Ops", OP_INC);
    add_primitive("sinc", "Stack Ops", OP_SINC);
    add_primitive("sincn", "Stack Ops", OP_SINCN);
    add_primitive("ssetn", "Stack Ops", OP_SSETN);
    // the extra "save" stack
    add_primitive("svpush", "Save Stack Ops", OP_SVPUSH);
    add_primitive("svpop", "Save Stack Ops", OP_SVPOP);
    add_primitive("svdrop", "Save Stack Ops", OP_SVDROP);
    add_primitive("svpick", "Save Stack Ops", OP_SVPICK);
    add_primitive("svdepth", "Save Stack Ops", OP_SVDEPTH);
    add_primitive("svclear", "Save Stack Ops", OP_SVCLEAR);
    // stack output
    add_primitive(".", "Stack Output", OP_SHOW);
    add_primitive("u.", "Stack Output", OP_SHOWUNSIGNED);
    add_primitive("f.", "Stack Output", OP_SHOWFLOAT);
    add_primitive("..", "Stack Output", OP_SHOWNOSPACE);
    add_primitive("u..", "Stack Output", OP_SHOWUNSIGNEDNOSPACE);
    add_primitive("f..", "Stack Output", OP_SHOWFLOATNOSPACE);
    add_primitive(".rj", "Stack Output", OP_SHOWINTRJ);
    add_primitive("u.rj", "Stack Output", OP_SHOWUNSIGNEDRJ);
    add_primitive("f.rj", "Stack Output", OP_SHOWRJ);
    add_primitive("f.pz", "Stack Output", OP_SHOWPZ);
    add_primitive(".s", "Stack Output", OP_SHOWSTACK);
    // boolean logic
    add_primitive("null", "Boolean", OP_NULL);
    add_primitive("false", "Boolean", OP_FALSE);
    add_primitive("true", "Boolean", OP_TRUE);
    add_primitive("=", "Boolean", OP_EQ);
    add_primitive("<>", "Boolean", OP_NOTEQ);
    add_primitive("<", "Boolean", OP_LT);
    add_primitive(">", "Boolean", OP_GT);
    add_primitive("<=", "Boolean", OP_LTE);
    add_primitive(">=", "Boolean", OP_GTE);
    add_primitive("f=", "Float Comparison", OP_FEQ);
    add_primitive("f<>", "Float Comparison", OP_FNOTEQ);
    add_primitive("f<", "Float Comparison", OP_FLT);
    add_primitive("f>", "Float Comparison", OP_FGT);
    add_primitive("f<=", "Float Comparison", OP_FLTE);
    add_primitive("f>=", "Float Comparison", OP_FGTE);
    add_primitive("assert", "Boolean", OP_ASSERT);
    // bit manipulation
    add_primitive("and", "Bit manipulation", OP_AND);
    add_primitive("or", "Bit manipulation", OP_OR);
    add_primitive("xor", "Bit manipulation", OP_XOR);
    add_primitive("not", "Bit manipulation", OP_NOT);
    add_primitive("<<", "Bit manipulation", OP_LSHIFT);
    add_primitive(">>", "Bit manipulation", OP_RSHIFT);
    // basic arithmetic
    add_primitive("+", "Arithmetic", OP_ADD);
    add_primitive("-", "Arithmetic", OP_SUB);
    add_primitive("*", "Arithmetic", OP_MUL);
    add_primitive("/", "Arithmetic", OP_DIV);
    add_primitive("%", "Arithmetic", OP_MOD);
    add_primitive("/%", "Arithmetic", OP_DIVMOD);
    add_primitive("*/", "Arithmetic", OP_MULDIV);
    add_primitive("*/%", "Arithmetic", OP_MULDIVMOD);
    add_primitive("abs", "Arithmetic", OP_ABS);
    add_primitive("min", "Arithmetic", OP_MIN);
    add_primitive("max", "Arithmetic", OP_MAX);
    add_primitive("f+", "Float Arithmetic", OP_FADD);
    add_primitive("f-", "Float Arithmetic", OP_FSUB);
    add_primitive("f*", "Float Arithmetic", OP_FMUL);
    add_primitive("f/", "Float Arithmetic", OP_FDIV);
    add_primitive("f%", "Float Arithmetic", OP_FMOD);
    add_primitive("fabs", "Float Arithmetic", OP_FABS);
    add_primitive("fmin", "Float Arithmetic", OP_FMIN);
    add_primitive("fmax", "Float Arithmetic", OP_FMAX);
    // float -> int
    add_primitive("fround", "Float -> Integer", OP_ROUND);
    add_primitive("fceil", "Float -> Integer", OP_CEIL);
    add_primitive("ffloor", "Float -> Integer", OP_FLOOR);
    add_primitive("i>f", "Numeric Conversion", OP_ITOF);
    add_primitive("f>i", "Numeric Conversion", OP_FTOI);
    // higher math
    add_primitive("fpow", "Higher Math", OP_POWER);
    add_primitive("fsqrt", "Higher Math", OP_SQRT);
    add_primitive("fexp", "Higher Math", OP_EXP);
    add_primitive("flog", "Higher Math", OP_LOG);
    add_primitive("flog2", "Higher Math", OP_LOG2);
    add_primitive("flog10", "Higher Math", OP_LOG10);
    add_primitive("fe", "Higher Math", OP_E);
    // trig
    add_primitive("fpi", "Trigonometry", OP_PI);
    add_primitive("fsin", "Trigonometry", OP_SINE);
    add_primitive("fcos", "Trigonometry", OP_COS);
    add_primitive("ftan", "Trigonometry", OP_TAN);
    add_primitive("fasin", "Trigonometry", OP_ASINE);
    add_primitive("facos", "Trigonometry", OP_ACOS);
    add_primitive("fatan", "Trigonometry", OP_ATAN);
    add_primitive("fatan2", "Trigonometry", OP_ATAN2);
    add_primitive("fsinh", "Trigonometry", OP_SINH);
    add_primitive("fcosh", "Trigonometry", OP_COSH);
    add_primitive("ftanh", "Trigonometry", OP_TANH);
    // randomness
    add_primitive("frand", "Randomness", OP_RAND);
    // variables and arrays
    add_primitive("var", "Variables & Arrays", OP_VARIABLE);
    add_primitive("@", "Variables & Arrays", OP_PEEK);
    add_primitive("+@", "Variables & Arrays", OP_PEEKOFFSET);
    add_primitive("!", "Variables & Arrays", OP_POKE);
    add_primitive("inc!", "Variables & Arrays", OP_POKE_INC);
    add_primitive("+inc!", "Variables & Arrays", OP_POKEOFFSET_INC);
    add_primitive("+incn!", "Variables & Arrays", OP_POKEOFFSET_INCN);
    add_primitive("+setn!", "Variables & Arrays", OP_POKEOFFSET_SETN);
    add_primitive("allot", "Variables & Arrays", OP_ALLOT);
    add_primitive("create", "Variables & Arrays", OP_CREATE);
    add_primitive(",", "Variables & Arrays", OP_COMMA);
    add_primitive("here", "Variables & Arrays", OP_HERE);
    add_primitive("const", "Variables & Arrays", OP_CONSTANT);
    add_primitive("envget", "Variables & Arrays", OP_ENVGET);
    add_primitive("envset", "Variables & Arrays", OP_ENVSET);
    // sorting
    add_primitive("sortnums", "Array Sorting", OP_SORTNUMS);
    add_primitive("fsortnums", "Array Sorting", OP_SORTFLOATS);
    add_primitive("sortstrs", "Array Sorting", OP_SORTSTRS);
    // hash set & get
    add_primitive("h!", "Hashes", OP_HASHSET);
    add_primitive("h@", "Hashes", OP_HASHGET);
    add_primitive("hkeys", "Hashes", OP_HASHKEYS);
    // tree storage
    add_primitive("tmake", "Trees", OP_TREEMAKE);
    add_primitive("t!", "Trees", OP_TREESET);
    add_primitive("t@", "Trees", OP_TREEGET);
    add_primitive("twalk", "Trees", OP_TREEWALK);
    add_primitive("tdel", "Trees", OP_TREEDELETE);
    add_primitive("tdestroy", "Trees", OP_TREEDESTROY);
    // linked lists
    add_primitive("lmake", "Lists", OP_LISTMAKE);
    add_primitive("_lnext", "Lists", OP_LISTNEXT);
    add_primitive("l!", "Lists", OP_LISTSET);
    add_primitive("l@", "Lists", OP_LISTGET);
    add_primitive("lpush", "Lists", OP_LISTPUSH);
    add_primitive("lpop", "Lists", OP_LISTPOP);
    add_primitive("lins", "Lists", OP_LISTINSERT);
    add_primitive("lrem", "Lists", OP_LISTREMOVE);
    add_primitive("lsize", "Lists", OP_LISTSIZE);
    add_primitive("ldel", "Lists", OP_LISTDELETE);
    // branching/control
    add_primitive("times", "Branching", OP_TIMES);
    add_primitive("again", "Branching", OP_AGAIN);
    add_primitive("exittimes", "Branching", OP_EXITTIMES);
    add_primitive("for", "Branching", OP_FOR);
    add_primitive("next", "Branching", OP_NEXT);
    add_primitive("exitfor", "Branching", OP_EXITFOR);
    add_primitive("i", "Branching", OP_I);
    add_primitive("j", "Branching", OP_J);
    add_primitive("k", "Branching", OP_K);
    add_primitive("if", "Branching", OP_IF);
    add_primitive("else", "Branching", OP_ELSE);
    add_primitive("endif", "Branching", OP_ENDIF);
    add_primitive("return", "Branching", OP_RETURN);
    // time
    add_primitive("clock", "Time", OP_CLOCK);
    add_primitive("monoclock", "Time", OP_MONOCLOCK);
    add_primitive("_clock+", "Time", _OP_CLOCK_ADD);
    add_primitive("_clock%", "Time", _OP_CLOCK_MOD);
    add_primitive("_sleep_until", "Time", _OP_SLEEP_UNTIL);
    add_primitive("epoch", "Time", OP_EPOCH);
    add_primitive("epoch->dt", "Time", OP_EPOCH_TO_DT);
    add_primitive("dt->epoch", "Time", OP_DT_TO_EPOCH);
    add_primitive("sleep", "Time", OP_SLEEP);
    // output and string ops
    add_primitive("cr", "String Output", OP_CR);
    add_primitive("print", "String Output", OP_PRINT);
    // character emitters
    add_primitive("emit", "Character Emitters", OP_EMIT);
    add_primitive("uemit", "Character Emitters", OP_UEMIT);
    add_primitive("_stereo_out32", "Character Emitters", OP_STEREO_OUT32);
    add_primitive("_stereo_in32", "Character Emitters", OP_STEREO_IN32);
    // character types
    add_primitive("isalnum", "Character Types", OP_ISALNUM);
    add_primitive("isalpha", "Character Types", OP_ISALPHA);
    add_primitive("iscntrl", "Character Types", OP_ISCNTRL);
    add_primitive("isdigit", "Character Types", OP_ISDIGIT);
    add_primitive("isgraph", "Character Types", OP_ISGRAPH);
    add_primitive("islower", "Character Types", OP_ISLOWER);
    add_primitive("isprint", "Character Types", OP_ISPRINT);
    add_primitive("ispunct", "Character Types", OP_ISPUNCT);
    add_primitive("isspace", "Character Types", OP_ISSPACE);
    add_primitive("isupper", "Character Types", OP_ISUPPER);
    add_primitive("isxdigit", "Character Types", OP_ISXDIGIT);
    // string conversion
    add_primitive("tohex", "String Conversion", OP_TOHEX);
    add_primitive("tostr", "String Conversion", OP_TOSTR);
    add_primitive("tonum", "String Conversion", OP_TONUM);
    add_primitive("ord", "String Conversion", OP_ORD);
    add_primitive("tolower", "String Conversion", OP_TOLOWER);
    add_primitive("toupper", "String Conversion", OP_TOUPPER);
    // general string ops from C
    add_primitive("strlen", "String Ops", OP_STRLEN);
    add_primitive("str=", "String Ops", OP_STREQ);
    add_primitive("str<", "String Ops", OP_STRLT);
    add_primitive("str>", "String Ops", OP_STRGT);
    add_primitive("strfind", "String Ops", OP_STRFIND);
    add_primitive("strspn", "String Ops", OP_STRSPN);
    add_primitive("strcspn", "String Ops", OP_STRCSPN);
    add_primitive("strtok", "String Ops", OP_STRTOK);
    add_primitive("mempcpy", "String Ops", OP_MEMPCPY);
    add_primitive("memset", "String Ops", OP_MEMSET);
    // memory buffers
    add_primitive("mkbuf", "Memory", OP_MKBUF);
    add_primitive("free", "Memory", OP_FREE);
    add_primitive("mark", "Memory", OP_MARK);
    add_primitive("rewind", "Memory", OP_REWIND);
    add_primitive("memused", "Memory", OP_MEMUSED);
    // file
    add_primitive("import", "Files", OP_IMPORT);
    add_primitive("fopen", "Files", OP_FILEOPEN);
    add_primitive("fmemopen", "Files", OP_FILEMEMOPEN);
    add_primitive("fread", "Files", OP_FILEREAD);
    add_primitive("freadline", "Files", OP_FILEREADLINE);
    add_primitive("freadall", "Files", OP_FILEREADALL);
    add_primitive("fseek", "Files", OP_FILESEEK);
    add_primitive("ftell", "Files", OP_FILETELL);
    add_primitive("fwrite", "Files", OP_FILEWRITE);
    add_primitive("fflush", "Files", OP_FILEFLUSH);
    add_primitive("fclose", "Files", OP_FILECLOSE);
    add_primitive("redirect", "Files", OP_REDIRECT);
    add_primitive("seterr", "Files", OP_SETERR);
    add_primitive("setout", "Files", OP_SETOUT);
    add_primitive("flush", "Files", OP_FLUSH);
    // low-level (OS) file ops:
    add_primitive("open", "Files (no buffer)", OP_OPEN);
    add_primitive("read", "Files (no buffer)", OP_READ);
    add_primitive("write", "Files (no buffer)", OP_WRITE);
    add_primitive("close", "Files (no buffer)", OP_CLOSE);
    // tcp/udp networking using sockets
    add_primitive("tcplisten", "Sockets", OP_TCPLISTEN);
    add_primitive("tcpaccept", "Sockets", OP_TCPACCEPT);
    add_primitive("tcpconnect", "Sockets", OP_TCPCONNECT);
    add_primitive("udpsocket", "Sockets", OP_UDPSOCKET);
    add_primitive("udpbind", "Sockets", OP_UDPBIND);
    add_primitive("udpbind-any", "Sockets", OP_UDPBIND_ANY);
    add_primitive("udpconnect", "Sockets", OP_UDPCONNECT);
    add_primitive("udpsend", "Sockets", OP_UDPSEND);
    add_primitive("udprecv", "Sockets", OP_UDPRECV);
    add_primitive("udpclose", "Sockets", OP_UDPCLOSE);
    // block a SIGINT
    add_primitive("block_sigint", "Interrupt Blocking", OP_BLOCKSIGINT);
    add_primitive("unblock_sigint", "Interrupt Blocking", OP_UNBLOCKSIGINT);
    // os fork and exit
    add_primitive("fork", "Operating System", OP_FORK);
    add_primitive("exit", "Operating System", OP_EXIT);
    // info primitives
    add_primitive("primitives", "Info", OP_SHOWPRIMITIVES);
    add_primitive("words", "Info", OP_SHOWWORDS);
    add_primitive("constants", "Info", OP_SHOWCONSTS);
    add_primitive("variables", "Info", OP_SHOWVARS);
    // dynamic input
    add_primitive("exec", "Dynamic Input", OP_EXEC);
    add_primitive("input", "Dynamic Input", OP_INPUT);
    // regex -- now "private"
    add_primitive("_regcomp", "Regex", _OP_REGCOMP);
    add_primitive("_regexec", "Regex", _OP_REGEXEC);
    add_primitive("_regread", "Regex", _OP_REGREAD);
    // SQLite3 interface
    add_primitive("_sqlite_open", "SQLite", _OP_SQLITEOPEN);
    add_primitive("_sqlite_prepare", "SQLite", _OP_SQLITEPREPARE);
    add_primitive("_sqlite_step", "SQLite", _OP_SQLITESTEP);
    add_primitive("_sqlite_column", "SQLite", _OP_SQLITECOLUMN);
    add_primitive("_sqlite_finalize", "SQLite", _OP_SQLITEFINALIZE);
    add_primitive("_sqlite_exec", "SQLite", _OP_SQLITEEXEC);
    add_primitive("_sqlite_close", "SQLite", _OP_SQLITECLOSE);
    // portmidi
    add_primitive("_pm_list", "MIDI", _OP_PM_LIST);
    add_primitive("_pm_open_out", "MIDI", _OP_PM_OPENOUT);
    add_primitive("_pm_ws", "MIDI", _OP_PM_WS);
    add_primitive("_pm_wsr", "MIDI", _OP_PM_WSR);
    add_primitive("_pm_open_in", "MIDI", _OP_PM_OPENIN);
    add_primitive("_pm_read", "MIDI", _OP_PM_READ);
    add_primitive("_pm_close", "MIDI", _OP_PM_CLOSE);
    add_primitive("_pm_terminate", "MIDI", _OP_PM_TERMINATE);
    // OSC
    add_primitive("_osc_put_str", "OSC", _OP_OSC_PUT_STR);
    add_primitive("_osc_put_i32", "OSC", _OP_OSC_PUT_I32);
    add_primitive("_osc_put_f32", "OSC", _OP_OSC_PUT_F32);
    add_primitive("_osc_get_str", "OSC", _OP_OSC_GET_STR);
    add_primitive("_osc_get_i32", "OSC", _OP_OSC_GET_I32);
    add_primitive("_osc_get_f32", "OSC", _OP_OSC_GET_F32);
    add_primitive("_phasor", "DSP", _OP_DSP_PHASOR);
    add_primitive("_delay", "DSP", _OP_DSP_DELAY);
    add_primitive("_reverb", "DSP", _OP_DSP_REVERB);
    add_primitive("_fm", "DSP", _OP_DSP_FM);
    add_primitive("_sineloop", "DSP", _OP_DSP_SINELOOP);
    add_primitive("_tri", "DSP", _OP_DSP_TRI);
    add_primitive("_sawtooth", "DSP", _OP_DSP_SAWTOOTH);
    add_primitive("_wavetable", "DSP", _OP_DSP_WAVETABLE);
    add_primitive("_port", "DSP", _OP_DSP_PORT);
    add_primitive("_fast_sin", "DSP", _OP_DSP_FAST_SIN);
    add_primitive("_fast_tanh", "DSP", _OP_DSP_FAST_TANH);
    add_primitive("_reverb_cells", "DSP", _OP_DSP_REVERB_CELLS);
    // END
    add_primitive(0, 0, 0);  // end of primitives 'barrier'
};

void _show_primitives() {
    printf("\nThere are currently %i primitives implemented.\n", primitives_idx);
    printf("The following primitives are visible; invisible primitives start "
           "with '_' and are meant to be used privately by libraries:\n"
    );
    const struct primitive *pr = primitives;
    char *old_category = " ";
    char *new_category;
    for (int x=0; x < primitives_idx; x++)
    {
        new_category = (pr + x)->category;
        if (((pr + x)->name)[0] != '_')
        {
            if (strcmp(old_category, new_category))
            {
                printf("\n%-19s| ", new_category);
            }
            printf("%s ", (pr + x)->name);
        }
        old_category = new_category;
    }
    printf("\nWord Definitions   | : ; { } (see documentation)\n");
    printf("\nStrings are written by simply typing a string literal in double-quotes, e.g. \"Hello there!\".\n\n");
    fflush(ofp);
}

////////////////
// REPL STUFF //
////////////////

const char *illegal[] = {"times", "again", "exittimes",
                         "for", "next", "exitfor"};
DCLANG_LONG num_illegal = sizeof(illegal) / sizeof(illegal[0]);

const char *special[] = {"if", "else", "endif"};
DCLANG_LONG num_special = sizeof(special) / sizeof(special[0]);

// function to validate and return an error message if we are using control
// structures outside of a definition
DCLANG_LONG validate(const char *token) {
    DCLANG_LONG checkval = 1;
    for (DCLANG_LONG i=0; i < num_illegal; i++) {
        if (strcmp(token, illegal[i]) == 0) {
            printf("Error: '%s' -- illegal outside of function def.\n",
                   illegal[i]);
            checkval = 0;
            return checkval;
        }
    }
    return checkval;
}

// conditionals are 'special forms' that need to be handled in a certain
//   way by the compilation process:
DCLANG_LONG is_special_form(const char *token) {
    DCLANG_LONG checkval = 0;
    for (DCLANG_LONG i=0; i < num_special; i++) {
        if (strcmp(token, special[i]) == 0) {
            checkval = 1;
            return checkval;
        }
    }
    return checkval;
}

// Function to compile (or interpret) each incoming token
void compile_or_interpret(const char *token) {
    DCLANG_CELL number;
    const struct primitive *pr = primitives;
    DCLANG_LONG locals_idx = 0;
    DCLANG_LONG const_search_idx = const_idx - 1;
    DCLANG_LONG var_search_idx = var_map_idx - 1;

    if (token == 0) {
        revertinput();
        return;
    }
    // Search user-defined functions (words)
    DCLANG_LONG found = dclang_findword(token);
    if (found != -1) {
        if (def_mode) {
            if (strcmp(user_words[num_user_words - 1].name, token) == 0) {
                prog[iptr].opcode = OP_JUMPU;  // don't overflow the return stack
                prog[iptr++].param = found;
            } else {
                prog[iptr].opcode = OP_CALL;  // normal return stack save
                prog[iptr++].param = found;
            }
        } else {
            dclang_callword(found);
        }
        return;
    }
    // Search for a primitive word
    while (pr->name != 0) {
        if (strcmp(pr->name, token) == 0) {
            if ((def_mode) && (!is_special_form(pr->name))) {
                prog[iptr++].opcode = pr->opcode;
            } else {
                if (validate(token)) {
                    prog[iptr].opcode = pr->opcode;
                    dclang_execute();
                }
            }
            return;
        }
        pr++;
    }
    // Search for a local variable
    if (def_mode) {
        while (locals_idx < NUMLOCALS) {
            if (locals_keys[locals_idx] == NULL) break;
            if (strcmp((char *)locals_keys[locals_idx], token) == 0) {
                prog[iptr].opcode = OP_GET_LOCAL;
                prog[iptr++].param = locals_idx;
                return;
            }
            if ((strncmp((const char *)locals_keys[locals_idx], token, strlen(token)-1) == 0) && (strchr(token, '!') != NULL)) {
                prog[iptr].opcode = OP_SET_LOCAL;
                prog[iptr++].param = locals_idx;
                return;
            }
            locals_idx++;
        }
    }
    // Search for a constant
    while (const_search_idx >= 0) {
        if (strcmp(const_keys[const_search_idx], token) == 0) {
            if (def_mode) {
                prog[iptr].opcode = OP_PUSH;
                prog[iptr++].param = const_vals[const_search_idx];
            } else {
                push(const_vals[const_search_idx]);
            }
            return;
        }
        const_search_idx--;
    }
    // Search for a variable
    while (var_search_idx >= 0) {
        if (strcmp(var_keys[var_search_idx], token) == 0) {
            if (def_mode) {
                prog[iptr].opcode = OP_PUSH;
                prog[iptr++].param = var_vals[var_search_idx];
            } else {
                push(var_vals[var_search_idx]);
            }
            return;
        }
        var_search_idx--;
    }
    if (!dclang_parse_number(token, &number))
        goto syntax_error;
    {
        if (def_mode) {
            prog[iptr].opcode = OP_PUSH;
            prog[iptr++].param = number;
        } else {
            push(number);
        }
        return;
    }
    // Syntax error handling
syntax_error:
#ifdef DCLANG_SYNTAX_ERROR
    DCLANG_SYNTAX_ERROR();
#endif
    data_stack_ptr = 0;
    printf("%s -- syntax error.\n", token);
    return;
}

void _repl() {
    char *token;
    int locals_idx;
    while (strcmp(token = get_token(), "EOF")) {
        // Are we dealing with a function definition?
        if (strcmp(token, ":") == 0) {
            // grab name
            char *this_token;
            // TODO: validation
            this_token = dclang_strdup(get_token());
            // put name and current location in user_words lookup array
            user_words[num_user_words].name = this_token;
            user_words[num_user_words++].word_start = iptr;
            def_mode = 1;
            continue; // goto top of loop
        }
        // Are we dealing with locals declaration?
        if (strcmp(token, "{") == 0) {
            if (def_mode) {
                locals_idx = 0;
                while (strcmp(token = get_token(), "}")) {
                    // Add key to ongoing array of keys
                    locals_keys[locals_base_idx + locals_idx] = (DCLANG_PTR) dclang_strdup(token);
                    locals_idx += 1;
                }
                reverse_array(locals_keys + locals_base_idx, locals_idx - 1);
                // For each key up to the count, pop the stack
                // onto the locals_vals array:
                for (int i=0; i<locals_idx; i++) {
                    prog[iptr].opcode = OP_SET_LOCAL;
                    prog[iptr++].param = (DCLANG_CELL)i;
                }
            } else {
                printf("Illegal use of '{' (locals definition) outside of word definition\n");
            }
            continue; // goto top of loop
        }
        // Are we ending a word?
        if (strcmp(token, ";") == 0) {
            // Simply insert a return call into 'prog' where 'iptr' now points.
            prog[iptr++].opcode = OP_RETURN;
            def_mode = 0;
            continue; // goto top of loop
        }
        // Ok, finally 'compile' the token, or interpret it on-the-fly
        compile_or_interpret(token);
    }
    compile_or_interpret(0);
}

void dclang_call_primitive_opcode(DCLANG_LONG opcode) {
    prog[EXEC_TRAMPOLINE].opcode = opcode;
    prog[EXEC_TRAMPOLINE].param  = 0;
    prog[EXEC_TRAMPOLINE + 1].opcode = OP_RETURN;
    prog[EXEC_TRAMPOLINE + 1].param  = 0;
    dclang_callword(EXEC_TRAMPOLINE);
}

void _execfunc() {
    if (data_stack_ptr < 1)
    {
        printf("exec -- stack underflow; needs a string representing a word or primitive on the stack!\n");
        return;
    }
    DCLANG_PTR string_uint_addr = (DCLANG_PTR)POP;
    if (string_uint_addr < MIN_STR || string_uint_addr > MAX_STR)
    {
        perror("exec -- String address out-of-range.");
        return;
    }
    char *token_arg = (char *)string_uint_addr;
    const struct primitive *pr = primitives;

    // Search user-defined functions (words)
    DCLANG_LONG found = dclang_findword(token_arg);
    if (found != -1) {
        if (def_mode) {
            if (strcmp(user_words[num_user_words - 1].name, token_arg) == 0) {
                prog[iptr].opcode = OP_JUMPU;  // don't overflow the return stack
                prog[iptr++].param = found;
            } else {
                prog[iptr].opcode = OP_CALL;  // normal return stack save
                prog[iptr++].param = found;
            }
        } else {
            dclang_callword(found);
        }
        return;
    }
    // Search for a primitive word
    while (pr->name != 0) {
        if (strcmp(pr->name, token_arg) == 0) {
            if ((def_mode) && (!is_special_form(pr->name))) {
                prog[iptr++].opcode = pr->opcode;
            } else {
                if (validate(token_arg)) {
                    dclang_call_primitive_opcode(pr->opcode);
                }
            }
            return;
        }
        pr++;
    }
    printf("exec -- word not found: %s\n", token_arg);
    printf("If you call 'exec' repeatedly without using a string constant, "
           "it will result in the string memory getting into a bad state.\n"
           "HINT: try using a constant like: \n"
           "      \"foo\" const :foo \n"
           " and then calling 'exec' with the constant on the stack.\n");
}

void dclang_initialize() {
    clock_gettime(CLOCK_MONOTONIC, &dclang_monoclock_origin);
    setinput(stdin);                       // start input in sane state
    ofp = stdout;                          // start output in sane state
    if (!audio_flush_registered) {
        atexit(audio_flush);
        audio_flush_registered = 1;
    }
    execfunc = _execfunc;                  // assign the execfunc function to its pointer
    show_primitives = _show_primitives;    // assign the show_primtives function to its pointer
    repl = _repl;                          // assign the repl function to its pointer
    add_all_primitives();                  // register most of the primitives
    srand(time(NULL));                     // seed the random # generator
    global_hash_table = hcreate(1024*256); // create the global hash table
    hashwords = (char**)dclang_malloc(hashwords_size * sizeof(*hashwords));
}
