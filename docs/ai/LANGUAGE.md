# dclang Language Semantics

**Status:** AI reference for the experimental typed-cell branch
**Evidence:** `README.md`, `src/token.c`, `include/dclang.h`, and `src/libdclang.c` (2026-11-23).
**Scope:** Core syntax and execution model, not a complete primitive reference.
**Verification:** Source-reviewed unless explicitly marked as an executable test. No interpreter execution was performed for this draft.

## 1. Identity and programming model

dclang is a minimal, stack-based, reverse Polish notation (RPN) language. Its syntax and semantics are **not interchangeable with Forth**, despite shared vocabulary. Programs are sequences of whitespace-delimited tokens evaluated in order. A word consumes operands from and/or produces results on the data stack. User-defined words are compiled into interpreter instructions.

**AI rule:** Never infer the existence, argument order, or behavior of a word solely because a similarly named word exists in Forth, PostScript, or another concatenative language.

## 2. Tokens, comments, numbers, and strings

- Ordinary tokens are separated by whitespace (`src/token.c:get_token`).
- `#` starts a comment through the end of the line.
- Double quotes delimit string literals, which push a pointer/address value onto the stack. A string is not an implicit `(address length)` pair.
- Escapes implemented by `src/token.c:stringfunc`: `\\b`, `\\t`, `\\n`, `\\r`, `\\xHH`, `\\uHHHH`, and `\\UHHHHHHHH`. Other backslash-escaped characters are passed through literally by the current implementation.
- Decimal-point or decimal-exponent tokens are parsed as `DCLANG_FLT` and packed into a cell. Other numeric tokens are parsed as integers: a leading `-` selects signed parsing, while nonnegative input selects unsigned parsing. Hex integers are supported. The entire token must be valid.
- Unknown tokens produce a syntax error; the current `compile_or_interpret` implementation clears the data stack on this path.
- End-of-file terminates and executes a buffered final token even when the input has no trailing whitespace. This applies to files and `dclang -e` strings.

```dclang
# A comment
4 5 + .
"Hello there!" print cr
```

### Box-comment style

When writing or revising a boxed prose comment in dclang:

- Aim for a limit of approximately 80 columns, including the framing characters.
- Use an opening `# ` on each prose line. Wrap at word boundaries.
- Align the closing `#` on every row. The longest text line has exactly one space before its closing `#`. Pad shorter lines as needed, including lines folded before a long word.
- Separate paragraphs with an empty framed row. Use solid `#` borders of equal width, sized to fit the longest wrapped line.
- Avoid whitespace after the closing `#`.

For example:

```dclang
############################################################################
# Capture all registered controls into the pending bank and mark it ready. #
# A later capture replaces any unpublished values.                         #
#                                                                          #
# New paragraph for illustrating the principle in question!                #
#                                                                          #
# Previous paragraph didn't go more than one line but this one most        #
# certainly does, and notice how I folded 'certainly'...                   #
############################################################################
```

## 3. Data stack and output

The data stack is the central mechanism for passing arguments and results. Every stack and variable slot is one raw `uintptr_t` cell. The cell carries no runtime type tag: operators determine how its bits are interpreted. `DCLANG_FLT` is `double` when cells are 64-bit and `float` when cells are 32-bit.

`clock` returns the absolute realtime timestamp as two integer cells,
`( epoch-seconds nanoseconds )`, with identical representation on 32- and
64-bit targets. `monoclock` returns packed floating seconds elapsed since
interpreter initialization and is intended for benchmarks. Musical callers
should prefer the synchronization and gate API in `music_keyval.dc`, which
hides timestamp-pair arithmetic.

```dclang
4 5 + .              # prints 9, consuming the result
1 2 3 5 + 7 16 / .s  # shows the stack without consuming it
```

`.` pops and prints the cell as a signed integer, `u.` as an unsigned integer, and `f.` as `DCLANG_FLT` (always with a decimal point). `.s` displays every cell non-destructively as fixed-width hexadecimal, which is deliberately neutral about type. `i>f` numerically converts a signed integer to packed float; `f>i` converts packed float to signed integer.

Integer arithmetic and comparisons use `+ - * / % /% */ */% abs min max` and `= <> < > <= >=`. `*/ ( a b divisor -- quotient )` uses a signed double-width intermediate product. `/% ( dividend divisor -- quotient remainder )` and `*/% ( a b divisor -- quotient remainder )` match dclang's library `divmod` order, deliberately differing from Forth `/MOD`; the remainder is on top. They reject zero divisors and unrepresentable quotients. Floating-point operations use `f+ f- f* f/ f% fabs fmin fmax` and `f= f<> f< f> f<= f>=`; `f%` implements C `fmod` semantics. Higher math, trigonometry, and randomness likewise use the `f` prefix (`fsqrt`, `fpow`, `fsin`, `fpi`, `frand`, and so on). Bitwise operations and `<<`/`>>` operate on raw unsigned cell bits.

**Stack-effect convention for future reference:** `( before -- after )`, with the top of stack on the **right**. For example `dup ( x -- x x )`, `swap ( a b -- b a )`. These examples are conventional and must still be checked against implementation when generating the primitive registry.

The fused stack mutators avoid sequences of stack shuffles and arithmetic:

```dclang
4 inc                 # 5
10 20 30 1 sinc       # 10 21 30
10 20 30 5 2 sincn    # 15 20 30
10 20 30 99 1 ssetn  # 10 99 30
```

For `sinc`, `sincn`, and `ssetn`, the zero-based index addresses the stack after the index and any value operand have been consumed. `0` therefore changes the top remaining item. They manipulate raw cells; `sinc` and `sincn` perform integer-domain increments.

## 4. User-defined words

A named word is declared with a colon, a whitespace-separated name, its body, and a semicolon:

```dclang
: square dup * ;
5 square .
```

The REPL recognizes `:` and `;` as structural tokens. Definitions compile their bodies; calling a defined word executes its compiled instructions. **A space after `:` is required**: write `: square`, not `:square`.

The compiler recognizes user-defined words, primitives, local variables, constants, variables, and numeric literals. Words must exist when referenced unless a supported self-reference is being compiled. The implementation has special handling for a definition referring to itself; do not generalize this to arbitrary forward declarations.

### Word-definition layout

An unannotated one-line definition may put its opening `:` and closing `;`
on the same line.

```dclang
: myword { foo bar } foo bar * bar + ;
```

For multiline definitions and definitions with a stack-effect comment, put
the closing `;` on a line by itself, aligned with the opening `:`. Put the
stack-effect comment after the word name on the opening line, followed by
any local declaration on its own indented line. Indent the body so the
operations and their operands are easy to follow.

```dclang
: myword  # ( foo bar ) -- ( baz )
  { foo bar }
  foo
    bar
  *
    bar
  +
;
```

## 5. Conditionals

Inside a definition, use `if`, optionally `else`, and `endif`. `if` consumes a condition: zero is false and nonzero is true (`OP_JUMPZ`).

```dclang
: sign_label dup 0 > if "positive" else "not positive" endif ;
```

`if`, `else`, and `endif` are compilation-time special forms. **Use them inside compiled word definitions.** Do not infer that they are valid as free-standing interpreted control structures merely because their tokens are recognized.

## 6. Loops and counters

### `times ... again`

```dclang
: count7 7 times i . again ;
count7   # 0 1 2 3 4 5 6
```

The count is consumed at `times`; `i` exposes the innermost loop counter. `exittimes` exits a `times` loop. Loop forms `times`, `again`, `exittimes`, `for`, `next`, and `exitfor` are rejected outside definitions by `validate`.

**Current implementation caveat:** `OP_TIMES` enters the body unconditionally, and `OP_AGAIN` checks the count afterward. Consequently, a count of zero or less still executes the body once. This is a documented *current behavior/known pitfall*, not a recommended idiom. Guard nonpositive counts explicitly when required; do not assume zero iterations.

### `for ... next`

The README describes three arguments in this order: **limit, start, step** (its prose calls them “to/from/step”). The implementation pops `step`, then `start`, then `limit`.

```dclang
: count5 5 0 1 for i . next ;  # 0 1 2 3 4
```

`exitfor` exits a `for` loop. `i`, `j`, `k` access the current and outer loop counters, up to three levels as described in the README. The current implementation performs its termination test at `next`, so boundary behavior and step-zero cases require particular care. Do not assume a step of zero is safe.

## 7. Local variables

Locals are introduced within a definition by `{ name ... }`. The compiler emits instructions that pop incoming stack values into local slots; references to the names push their stored values. The implementation currently allocates eight local slots per call frame. See `src/libdclang.c:_repl`, `OP_SET_LOCAL`, and `OP_GET_LOCAL`.

**Open verification items:** Document a tested multi-argument example establishing exact name-to-stack order; verify local assignment spelling and nested-call behavior before recommending these patterns. The compiler recognizes local-name tokens and a suffix-`!` assignment pattern, but the exact supported spelling and edge cases deserve tests.

## 8. Variables, arrays, and constants

```dclang
var mynum
42 mynum !
mynum @ .

var myarray 4 allot
3 myarray !
5 myarray 1 + !
myarray 1 + @ .

create initialized 3 , 5 , 7 , 11 ,
```

Variables and arrays share a global cell-storage model. `var` declares a named slot; immediately following it with `n allot` reserves `n` total cells for that variable; `!` stores using `( value slot -- )`; `@` fetches using `( slot -- value )`. Arrays are zero-indexed and the README warns that bounds are not automatically protected. `create` with `,` provides an alternative sequential initialization pattern. `,` is an **operator**, not punctuation.

Offset and fused mutation primitives avoid separate address arithmetic, fetches, and stores:

```dclang
create values 10 , 20 , 30 ,
values 1 +@          # pushes 20
values inc!          # values[0] becomes 11
values 2 +inc!       # values[2] becomes 31
5 values 1 +incn!    # values[1] becomes 25
99 values 2 +setn!   # values[2] becomes 99
```

Their signatures are `( base offset -- value )`, `( slot -- )`, `( base offset -- )`, `( increment base offset -- )`, and `( value base offset -- )`, respectively. Treat the base and offset as data-memory cell indices, not byte pointers.

A constant is declared by placing its value on the stack and using `const` with a name:

```dclang
42 const ANSWER
ANSWER .
```

## 9. Different container operand orders are intentional

Do **not** impose one operand-order convention on every data structure.

- Global variables: `value slot !`, `slot @`.
- Global string hash: `value key h!`, `key h@`.
- Trees: `tree key value t!`, `tree key t@`.
- Lists: `list index l@`, `list value lpush`.

Lists and trees are intentionally **container-first** to support chaining:

```dclang
outer_list 0 l@ 1 l@
```

This retrieves index 1 from the list at index 0 of `outer_list`. The compositional order is a deliberate design decision described in the README. Consult primitive source for mutation and deletion signatures not shown here.

## 10. Imports and library dependencies

```dclang
"examples/some_primes.dc" import
```

Libraries are ordinary `.dc` files loaded using `import`. `DCLANG_LIBS` is the documented environment variable pointing to the library directory. **Do not assume a library word is available until its defining module has been imported**, unless a source-verified initialization path loads it automatically. Import paths and dependency conventions need a separate standard-library index.

## 11. Ahead-of-time DSP compilation

`dclang2c-dsp` is a separate host-side patch compiler for a bounded stereo DSP entry word with stack effect `( -- left right )`. It is not a general dclang-to-C compiler. It uses the dclang frontend to import and execute setup, then statically traces the selected compiled word and emits standalone C. Generated code exposes:

```c
void dclang2c_init(void);
void dclang2c_render(float *interleaved_output, size_t frames);
```

The generated VM uses raw `uintptr_t` cells and explicit integer/float operations. The render API defaults to interleaved `float` for Bela and can be compiled with `DCLANG2C_SAMPLE_TYPE=double` for a matching desktop caller. Set `DCLANG2C_CELL_BITS=32` during translation for Bela or `64` for a 64-bit target; generated C rejects a mismatched target width. The current subset supports statically resolved word calls, locals, balanced conditionals, selected scalar operations, variable reads and writes, `frand`, and the private oscillator, port, delay, and reverb kernels. The reverb kernel embeds the generated Phiverb implementation and processes one sample per call. It rejects loops, dynamic execution, audio I/O in the entry word, and unsupported primitives. The generated program has one state instance and fixes `SR` when the source is compiled. Setup code is executed by the compiler, so compile only trusted `.dc` input.

Generated 32-bit code uses float libm by default. Defining
`DCLANG_MATH_NEON` selects Bela's approximate `math_neon` functions for the
supported scalar operations; the `bela-dsp` targets enable this backend and
request the `math_neon` Bela library automatically.

Generated programs expose name-resolved integer and float control accessors.
Only the render thread may apply setters, between audio blocks; receiver
threads should communicate with it through atomics or a bounded queue. The
OSC-controlled drum-machine example follows this ownership rule.

An ordinary infinite playback word is not a valid entry point. Refactor one-sample work into a bounded helper that leaves exactly two samples. Control-rate or note-rate calculations should update explicit variables outside the per-sample oscillator work when their values do not need audio-rate recomputation.

## 12. Strings, addresses, and memory ownership

Strings are represented as address values on the stack. `src/token.c:stringfunc` allocates string storage from the interpreter memory pool and null-terminates it. The source comments explicitly warn that repeated string creation consumes memory unless reclaimed; reuse strings by binding them to `const` or `var` when appropriate. The language is not garbage-collected.

`mkbuf`, `free`, `mark`, `rewind`, and other allocation facilities must be documented with precise lifetime/ownership rules before an AI should generate complex memory-management code. Never assume Python-like automatic object lifetime.

## 13. Source-of-truth and AI validation rules

Before producing nontrivial dclang code:

1. Verify every primitive and library word exists in this version.
2. Trace the stack from left to right, with top of stack on the right.
3. Confirm operand order separately for arrays, hashes, trees, and lists.
4. Use control structures within compiled definitions.
5. Confirm library imports and dependencies.
6. Check allocation ownership and string lifetime.
7. Distinguish tested behavior from source-reviewed assumptions.
8. When possible, run the program with the actual interpreter and report its output.

## 14. Known issues and open questions

- `times` count <= 0 executes its body once in the current source.
- `for` termination is checked after body execution; test zero/negative/overshooting cases before depending on them.
- Exact local-variable assignment examples need executable confirmation.
- Error handling and stack underflow behavior are primitive-specific.
- Raw cells are intentionally untagged; mixed-domain arrays and applying the wrong typed operator are caller responsibility.
- The primitive and standard-library inventories belong in separate reference documents; **this file does not claim to list all supported words**.

## 15. Source map

| Topic | Primary evidence |
| --- | --- |
| Intro, examples, composability | `README.md` |
| Tokenization, strings, comments | `src/token.c:get_token`, `src/token.c:stringfunc` |
| Definitions and locals declaration | `src/libdclang.c:_repl` |
| Word lookup and compilation | `src/libdclang.c:compile_or_interpret` |
| Loop execution | `src/libdclang.c:OP_TIMES`, `OP_AGAIN`, `OP_FOR`, `OP_NEXT` |
| Conditionals | `src/libdclang.c:OP_IF`, `OP_ELSE`, `OP_ENDIF`, `OP_JUMPZ` |
| Local runtime | `src/libdclang.c:OP_SET_LOCAL`, `OP_GET_LOCAL` |
| Fused stack and variable mutation | `src/libdclang.c:OP_INC` through `OP_SSETN`, `OP_PEEKOFFSET` through `OP_POKEOFFSET_SETN` |
| DSP wrappers and state layout | `lib/dsp.dc`, `include/dclang_osc.h`, `include/dclang_dsp.h`, `include/dclang_phiverb.h` |
| Faust reverb generation | `contrib/generate_phiverb.py` |
| Approximate DSP math | `include/dclang_fast_math.h` |
| Ahead-of-time DSP compilation | `tools/dclang2c-dsp/dclang2c-dsp.c` |

*Next phase: extend runtime verification beyond the current assertion fixtures and source-reviewed DSP signatures.*


## Boolean and bitwise semantics (runtime-observed, v0.6)

The interpreter uses `-1` as the canonical true value and `0` as false. Comparisons such as `2 3 <` and `2 2 =` yield `-1`. Branch conditions use nonzero truthiness. Bitwise `not` computes a complement (`0 not` yields `-1`, `1 not` yields `-2`), and `and`/`or` are bitwise, not Boolean-normalizing. Distinguish canonical Boolean values from arbitrary truthy integers. See `stdlib_boolean_and_edge_results.json`.
