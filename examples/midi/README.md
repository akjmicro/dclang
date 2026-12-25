# MIDI setup

Each of the scripts work by setting up a device using the portmidi bindings
created in lib/midi.dc

You can get an enumeration of MIDI devices on your machine by simply 
importing that library in a dclang interactive shell. For example:

```
aaron@aaron-XPS-13-9350:~/programs/dclang/examples/midi$ dclang
Welcome to dclang! Aaron Krister Johnson, 2018-2024
Make sure to peruse README.md to get your bearings!
You can type 'primitives' to see a list of all the primitive (c-builtin) words.
You can type 'words' to see a list of functions defined within dclang.

There are currently 197 primitives implemented.
The following primitives are visible; invisible primitives start with '_' and are meant to be used privately by libraries:

Boolean            | null false true = <> < > <= >= assert 
Bit manipulation   | and or xor not << >> 
... # rest of shell heading cut for space....

"midi.dc" import   # <=== THIS IS WHAT YOU TYPE (AND HIT RETURN)

# BELOW IS WHAT dclang WILL OUTPUT

Here are your available MIDI devices:
0: ALSA, Midi Through Port-0 (default output)
1: ALSA, Midi Through Port-0 (default input)
2: ALSA, VirMIDI 1-0 (output)
3: ALSA, VirMIDI 1-0 (input)
4: ALSA, VirMIDI 1-1 (output)
5: ALSA, VirMIDI 1-1 (input)
6: ALSA, VirMIDI 1-2 (output)
7: ALSA, VirMIDI 1-2 (input)
8: ALSA, VirMIDI 1-3 (output)
9: ALSA, VirMIDI 1-3 (input)

PM_IN is not set in your environment!
MIDI input functionality will not work.
If you need this, please exit from dclang, set that value, and try again!
PM_OUT is not set in your environment!
MIDI output functionality will not work.
If you need this, please exit from dclang, set that value, and try again!
```

So, notice the message that we haven't selected a device. Now that we 
know what they are, let's say I want to use `ALSA, VirMIDI 1-0 
(output)`, a virtual port, to send data to. Simple, that's `PM_OUT=2`, 
so let's export that.

```
aaron@aaron-XPS-13-9350:~/programs/dclang/examples/midi$ export PM_OUT=2
```

And, let's check again in `dclang` that it picks up:

```
aaron@aaron-XPS-13-9350:~/programs/dclang/examples/midi$ dclang
Welcome to dclang! Aaron Krister Johnson, 2018-2024
Make sure to peruse README.md to get your bearings!
You can type 'primitives' to see a list of all the primitive (c-builtin) words.
You can type 'words' to see a list of functions defined within dclang.

... # cut head again for brevity

"midi.dc" import    # <==== type this again and hit return

Here are your available MIDI devices:
0: ALSA, Midi Through Port-0 (default output)
1: ALSA, Midi Through Port-0 (default input)
2: ALSA, VirMIDI 1-0 (output)
3: ALSA, VirMIDI 1-0 (input)
4: ALSA, VirMIDI 1-1 (output)
5: ALSA, VirMIDI 1-1 (input)
6: ALSA, VirMIDI 1-2 (output)
7: ALSA, VirMIDI 1-2 (input)
8: ALSA, VirMIDI 1-3 (output)
9: ALSA, VirMIDI 1-3 (input)

PM_IN is not set in your environment!
MIDI input functionality will not work.
If you need this, please exit from dclang, set that value, and try again!
Opening device number: 2 

```

Great, it's now registered, via an environment variable, that we want to open
`PM_OUT` number `2`. (ATM, we don't have to worry about the fact
that `PM_IN` is unset.

Now, many of these scripts use parameters set in the file-based 
key/value store (whose library implementation is part of music.dc, but 
defined in music_keyval.dc) to communicate variables to a live MIDI 
process. We can control these variables one of two ways: either directly 
change them via a shell script (see mset.sh), or -- start a little 
`dclang` web-server that serves a page with GUI widgets in your browser, 
and have AJAX messages update the same variables, which will be picked 
up by the separate `dclang` process that is running a MIDI script.

Here's how to start the server (you only type what's after the end of 
the shell prompt, which ends with `$`), where all this stuff will live 
will depend on how and where you've installed `dclang`:

```
aaron@aaron-XPS-13-9350:~/programs/dclang$ cd examples
aaron@aaron-XPS-13-9350:~/programs/dclang/examples$ dclang keyval_control.dc
running acceptloop; serving on port 7651 
```

The message tells us the interface is being served on port `7651`, so 
open you browser to `localhost:7651` in the address bar, and enjoy the 
widgets you'll see. Each will update a parameter behind-the-scenes. In a 
separate shell, you can start one of the example midi scripts that live 
in `examples/midi`. Note that this set of widgets covers most of the 
variables you'll encounter over the scripts, so not every parameter is 
used by any one script.

## Text sequencer in 7.2.0

Run `PM_OUT=<device> CHAN=2 dclang midi_text_seq.dc` for channel 2.
Replace `<device>` with the output device number. Control files live in
`/tmp/keys`. The shared `rhythm_type` file selects the duration source.

| rhythm_type | Duration for each pitch |
| --- | --- |
| `sequence` | Use the latest duration in `seq2`. A new score starts at one beat. |
| `string` | Cycle through `rh2` independently of the pitch cycle. |
| `euclidean` | Use the Euclidean generator. |

An unset or unrecognized rhythm type gives one beat per pitch. To retain
the previous text sequencer timing, set `rhythm_type` to `sequence`.
The score still tracks duration changes in other modes, so switching back
uses the current duration without restarting the pitch cycle.

Each whitespace-separated pitch in `seq2` can be a letter with accidentals
and optional octave, an integer EDO degree, an absolute ratio (`n/d`), or
a relative ratio (`d:n`). A silent transition (`d;n`) updates the degree
without consuming a rhythm step. A duration token (`n\d`) sets the length
in whole notes, so `1\4` is one beat.

`at2` and `gt2` each accept a scalar or a repeating whitespace-separated
pattern. In a score, omit the channel number to use the startup channel.
With `CHAN=2`, `at=75` and `at2=75` both replace `at2` with one value
and apply to the next pitch. An explicit number always targets that channel.
The shorthand works for all channel controls, including `gt`, `rh` and `tr`.
Global keys such as `edo` and `bpm` and custom keys keep their exact names.

### Migrating symbolic scores

Use `midi_text_seq.dc` in place of `midi_sym_seq.dc`. Move the contents
of each `symN` file to `seqN` for the same channel, preserving any existing
score you want to keep. In library callers, replace `do_symbol_string`
with `do_seq_string` and read the pitch before calling `do_attack_string`
and `rhythm_generator` so inline edits apply to that event.

## Custom gamuts

Set `scale_type` to `custom`. The `gamut` file accepts the same pitch tokens
as the text sequencer. Integer degrees use the current `edo`. Ratios retain
their log₂ octave values until `data_player` rounds the result to an EDO
degree. Changing `edo` reloads the gamut even when its text stays the same.

With `edo` set to 53 and mode and transposition at zero, these gamuts
produce the same four degrees when indexed through `data_player`.

| Notation | Contents of `gamut` |
| --- | --- |
| EDO degrees | `0 17 31 53` |
| Absolute ratios | `1/1 5/4 3/2 2/1` |
| Relative ratios | `0 4:5 5:6 3:4` |
| Mixed | `C Ev 3/2 C5` |

The octave counts as its own entry. A relative transition starts from the
previous gamut pitch, initially unison. A silent transition (`d;n`) updates
that pitch without adding an entry. Gamut parsing ignores duration tokens
and key assignments and leaves the sequencer position and pitch untouched.
The gamut holds up to 128 entries.
