#ifndef JFSH_BUILTINS_MATH_H
#define JFSH_BUILTINS_MATH_H
// jfsh/builtins/math.h — arithmetic for $((…)), (( )), `let`, subscripts
// and `[[ … -eq … ]]`.
//
// A port of zsh's math.c: an operator-precedence parser that evaluates as
// it parses, with zsh's value stack (100 entries, "stack overflow" past
// that) and its recursion limit (256 nested evaluations of parameter
// values, subscripts and function arguments).  The parser itself keeps its
// pending operators on a heap stack, so nesting depth is not bounded by
// the C++ stack.
//
// Values are 64-bit integers or doubles: a float literal (`1.5`, `1e3`,
// `.5`), a float parameter, `Inf`/`NaN`, or an integer `**` a negative
// exponent makes the result a float, and an operator with a float operand
// gives a float (comparisons give integers; the bitwise and logical
// operators truncate floats to integers).  Integers wrap around on
// overflow.
//
// Operators, binding tightest first, by zsh's default precedence:
//   unary + - ! ~ ++ --, postfix ++ --
//   << >>
//   &
//   ^
//   |
//   **  (right-assoc)
//   * / %
//   + -
//   < <= > >=
//   == !=
//   &&
//   || ^^
//   ?:
//   = += -= *= /= %= **= <<= >>= &= ^= |= &&= ||= ^^=
//   ,
// With C_PRECEDENCES the binary operators follow C instead:
//   ** > * / % > + - > << >> > < <= > >= > == != > & > ^ > | > && > ^^ > ||
// As in zsh, `^^=` computes `a ^^ b` without assigning it.
//
// Names evaluate without `$`, and `name[sub]` indexes an array (or the
// characters of a scalar, `name[i,j]` a range) or an associative array;
// an unset or empty name is 0, and a name holding an expression is
// evaluated recursively.  `$` is $$, `?` in operand position is $?, `#`
// alone is $#, `#name` the code of $name's first character and `##c` the
// code of c.  Literals: decimal, 0x hex, 0b binary, zsh's base#digits
// (0#… picks the base from a 0, 0x or 0b prefix), `0` octal under
// OCTAL_ZEROES, with `_` allowed between digits.  FORCE_FLOAT makes
// integer constants floats.

#include <string>
#include <string_view>

#include <jfsh/core/aliases.h>
#include <jfsh/core/options.h>
#include <jfsh/core/param.h>
#include <jfsh/core/types.h>

namespace jfsh {

struct ExecContext;
struct MathFuncRegistry;  // forward — defined in jfsh/modules/module.h

// zsh's mnumber.
struct MathNum {
  bool       is_float = false;
  s::int64_t i        = 0;
  double     d        = 0.0;

  static MathNum of(s::int64_t v) noexcept { return {false, v, 0.0}; }
  static MathNum of(double v)     noexcept { return {true, 0, v}; }

  // Floats truncate toward zero, saturating at the integer range.
  s::int64_t as_int()   const noexcept;
  double     as_float() const noexcept { return is_float ? d : static_cast<double>(i); }
  bool       truthy()   const noexcept { return is_float ? d != 0.0 : i != 0; }
};

// zsh's outputradix and outputunderscore: `[#16]` (`16#FF`), `[##16]`
// (`FF`, no base) and `[#_3]` (digits grouped by `_`) in an expression
// say how its result is written.  0 for none.
struct MathOutput {
  int radix      = 0;
  int underscore = 0;
};

struct MathOptions {
  // Reads `name[(flags)…]`, a subscript with flags, through the expander
  // (words[(I)-x] in (( … ))), failing as the expander does; without it
  // such a subscript is arithmetic.
  func<Result<str>(const str& name, const str& sub, bool from_one)> flagged_element;
  // The shell whose $?, $$, $# and $ARGC/$argv `?`, `$`, `#` and those
  // names read; without one they are 0 (and the names unset).
  const ExecContext* shell = nullptr;
  // Gets zsh's lastbase: the base of the last constant written with one
  // (`16#ff`, `0x10`, an OCTAL_ZEROES `010`), else -1.  An integer
  // parameter with no base of its own takes it when assigned.
  int* last_base = nullptr;
  // Gets the output format the expression asked for (MathOutput).
  MathOutput* output = nullptr;
  bool force_float        = false;   // FORCE_FLOAT
  bool octal_zeroes       = false;   // OCTAL_ZEROES
  bool c_bases            = false;   // C_BASES: `0xFF` for base 16
  bool c_precedences      = false;   // C_PRECEDENCES
  bool ksh_arrays         = false;   // KSH_ARRAYS: 0-based subscripts
  bool ksh_zero_subscript = false;   // KSH_ZERO_SUBSCRIPT: $a[0] = $a[1]
  bool no_unset           = false;   // NO_UNSET: an unset name is an error
  bool multibyte          = true;    // MULTIBYTE: subscripts count code points
  bool sh_emulation       = false;   // NaN and Inf are names
  bool posix_identifiers  = false;   // POSIX_IDENTIFIERS: a new name is a scalar
  // A subscript's index (zsh's mathevalarg): a character no expression
  // takes ends it, unread (`$a[2\,3]`, `$a[2@]`), with no error.
  bool arg                = false;
};

MathOptions math_options(const OptionState& opts) noexcept;
// The options of `ctx`, with `shell` set to it.
MathOptions math_options(const ExecContext& ctx) noexcept;

// `funcs` is the loaded modules' math function registry (zsh/mathfunc,
// zsh/datetime, …).  Pass nullptr when the caller has no shell context.
Result<MathNum>    math_eval (strv expr, ParamTable& params, const MathOptions& opts = {},
                              const MathFuncRegistry* funcs = nullptr);
// zsh's lastmathval: the value of the last expression evaluated, which a
// `functions -M` function returns.
MathNum last_math_value() noexcept;
// zsh's mathevali where its caller goes on after an error: the error is
// told (once: zsh's errflag silences later ones, which are 0) and the line
// ends; the value is the one read before text left over (`5 @` is 5),
// else 0.
s::int64_t math_eval_told(strv expr, ExecContext& ctx);
// math_eval converted to an integer, for counts, indexes and `typeset -i`.
Result<s::int64_t> arith_eval(strv expr, ParamTable& params, const MathOptions& opts = {},
                              const MathFuncRegistry* funcs = nullptr);

// The text of a result as $((…)) prints it: an integer in decimal, a float
// with 17 significant digits and always a `.` or exponent (`10.`, `1.5`,
// `1e+20`), or `Inf`, `-Inf`, `NaN`.
str format_math(const MathNum& n);
// The same in the format `out` asks for (zsh's arithsubst): an integer,
// or with a radix a float made one, through convbase; a float's digits
// grouped from the point.
str format_math(const MathNum& n, const MathOutput& out, bool cbases, bool octal_zeroes);

// Whether `sub` starts with subscript flags, `(…)` holding only zsh's
// flag letters (w p f r R k K i I e, and s n b with a delimited argument);
// any other `(` starts an arithmetic index (`a[(1+1)]`).
bool is_subscript_flags(strv sub) noexcept;

// Whether a subscript's parentheses pair up, quoted or not (a backslash
// quotes the next character), as zsh's parse_subscript needs.
inline bool parens_pair(strv sub) noexcept {
  if (sub.find_first_of("()") == strv::npos) return true;
  int depth = 0;
  for (s::size_t k = 0; k < sub.size() and depth >= 0; ++k) {
    if (sub[k] == '\\') ++k;
    else if (sub[k] == '(') ++depth;
    else if (sub[k] == ')') --depth;
  }
  return depth == 0;
}

// zsh's zstrtol: from `pos`, blanks and a sign, then digits in `base` (0
// picks 8, 16 or 2 from a 0, 0x or 0b prefix, else 10), with `_` between
// them when `underscore`.  A number too long for 64 bits keeps the digits
// that fit, with zsh's warning, which shows `text` from the first digit
// on.  `end` is where the digits stop.  A base outside 2..36 reads
// nothing and sets `bad_base` (with `base` the one asked for).
struct ParsedLong {
  s::int64_t value    = 0;
  s::size_t  end      = 0;
  int        base     = 10;
  bool       bad_base = false;
};
ParsedLong zstrtol(strv text, s::size_t pos, int base, bool underscore = false);

}  // namespace jfsh

#endif  // JFSH_BUILTINS_MATH_H
