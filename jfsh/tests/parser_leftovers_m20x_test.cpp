// M20 phase 20x: parser and lexer leftovers (TODO.md's Left lists): the
// parser's cmdstack for PS2's %_ (zsh's cmdpush and cmdpop in lex.c and
// parse.c), the error of a process substitution whose commands don't
// parse, a nested `$((` that is commands with a comment or here-document,
// `}<(…)`, `{a}<(…)` and `2<(…)` as words, an array's separators checked
// as it is parsed, a list ending at `|` in an `if`, and the line of a short
// function body's error.  Expected values from zsh 5.9 (`zsh -f -c`, `zsh
// -f -i` reading standard input).

#include <string>

#include <gtest/gtest.h>
#include <shell_fixture.h>
#include <more_input.h>

#include <jfsh/parser/parser.h>

namespace jfsh {
namespace {

using test::incomplete_cmd_stack;
using test::Shell;
using test::TempDir;

void expect(strv script, strv out, strv err = {}, int rc = -1) {
  Shell sh;
  auto r = sh.run(script);
  EXPECT_EQ(r.out, out) << script;
  EXPECT_EQ(r.err, err) << script;
  if (rc >= 0) { EXPECT_EQ(r.rc, rc) << script; }
}

// zsh's cmdnames (prompt.c), as %_ shows the stack: outermost first.
str stack_names(strv src) {
  static constexpr strv NAMES[] = {
    "for", "while", "repeat", "select", "until", "if", "then", "else", "elif", "math",
    "cond", "cmdor", "cmdand", "pipe", "errpipe", "foreach", "case", "function", "subsh",
    "cursh", "array", "quote", "dquote", "bquote", "cmdsubst", "mathsubst", "elif-then",
    "heredoc", "heredocd", "brace", "braceparam", "always",
  };
  str out;
  for (char c : incomplete_cmd_stack(src).value_or("<complete>")) {
    if (not out.empty()) out += ' ';
    out += NAMES[static_cast<unsigned char>(c)];
  }
  return out;
}

// What the lexer and the parser are inside where the input ends, as zsh's
// cmdstack has it when its lexer asks for more.
TEST(ParserLeftoversM20x, CmdStackWhereTheInputEnds) {
  EXPECT_EQ(stack_names("if true"), "if");
  EXPECT_EQ(stack_names("if true\nthen"), "then");
  EXPECT_EQ(stack_names("if true; then :; elif false"), "elif");
  EXPECT_EQ(stack_names("if true; then :; elif false; then"), "elif-then");
  EXPECT_EQ(stack_names("if true; then :; else"), "else");
  EXPECT_EQ(stack_names("for x in a\ndo while false\ndo echo \"a"), "for while dquote");
  EXPECT_EQ(stack_names("foreach x (a)"), "foreach");
  EXPECT_EQ(stack_names("until true"), "until");
  EXPECT_EQ(stack_names("repeat 2"), "repeat");
  EXPECT_EQ(stack_names("select x in a"), "select");
  EXPECT_EQ(stack_names("case a in"), "case");
  EXPECT_EQ(stack_names("("), "subsh");
  EXPECT_EQ(stack_names("{"), "cursh");
  EXPECT_EQ(stack_names("{ :; } always {"), "always");
  EXPECT_EQ(stack_names("f() {"), "function");
  EXPECT_EQ(stack_names("function g {"), "function");
  EXPECT_EQ(stack_names("() {"), "function");
  EXPECT_EQ(stack_names("f() ("), "function subsh");
  EXPECT_EQ(stack_names("[[ a =="), "cond");
  EXPECT_EQ(stack_names("(( 1 +"), "math");
  EXPECT_EQ(stack_names("for ((i=0;"), "for math");
  EXPECT_EQ(stack_names("echo a |"), "pipe");
  EXPECT_EQ(stack_names("echo a |\ncat |"), "pipe pipe");
  EXPECT_EQ(stack_names("echo a |&"), "errpipe");
  EXPECT_EQ(stack_names("true &&\nfalse ||"), "cmdand cmdor");
  EXPECT_EQ(stack_names("echo a && { echo b ||"), "cmdand cursh cmdor");
  EXPECT_EQ(stack_names("echo 'a"), "quote");
  EXPECT_EQ(stack_names("echo $'a"), "quote");
  EXPECT_EQ(stack_names("echo `echo"), "bquote");
  EXPECT_EQ(stack_names("echo \"`echo"), "dquote bquote");
  EXPECT_EQ(stack_names("echo $(echo"), "cmdsubst");
  EXPECT_EQ(stack_names("echo $(if true"), "cmdsubst if");
  EXPECT_EQ(stack_names("echo $((1+"), "mathsubst");
  EXPECT_EQ(stack_names("echo $(( $(echo"), "mathsubst cmdsubst");
  EXPECT_EQ(stack_names("echo $(( 1 + $[2 +"), "mathsubst mathsubst");
  EXPECT_EQ(stack_names("echo $[1+"), "mathsubst");
  EXPECT_EQ(stack_names("echo ${a"), "braceparam");
  EXPECT_EQ(stack_names("echo ${a:-{"), "braceparam brace");
  EXPECT_EQ(stack_names("echo \"${a"), "dquote braceparam");
  EXPECT_EQ(stack_names("echo ${a:-\"x"), "braceparam dquote");
  EXPECT_EQ(stack_names("print ${(j:,:)${(f)\"$(echo"),
            "braceparam braceparam dquote cmdsubst");
  EXPECT_EQ(stack_names("cat <<E"), "heredoc");
  EXPECT_EQ(stack_names("cat <<-E"), "heredocd");
  EXPECT_EQ(stack_names("cat <<E | while read l"), "pipe while heredoc");
  EXPECT_EQ(stack_names("echo $(cat <<E"), "cmdsubst heredoc");
  EXPECT_EQ(stack_names("cat <(echo"), "cmdsubst");
  EXPECT_EQ(stack_names("a=("), "array");
  EXPECT_EQ(stack_names("x=( $(echo"), "array cmdsubst");
  EXPECT_EQ(stack_names("while true; do ("), "while subsh");
  EXPECT_EQ(stack_names("echo a \\"), "");
}

// Whether more input is needed: what the lexer and the parser ask for.
TEST(ParserLeftoversM20x, CmdStackSaysWhetherTheInputIsComplete) {
  for (strv src : {"if true", "echo a \\", "cat <<E", "echo 'a", "echo $(echo", "a=(", "f() {",
                   "echo a |", "if |", "case a in", "[[ a ==", "(( 1 +", "echo `x", "x=$(( 1 +",
                   "for i (1 2)", "echo ${a", "echo $'a", "echo a ("})
    EXPECT_TRUE(incomplete_cmd_stack(src)) << src;
  for (strv src : {"if true; then :; fi", "echo a", "cat <<E\nx\nE", "echo $(echo)", "a=(x)",
                   "f() { :; }", "echo a && b", "# c", "echo a # c", "echo a; | b",
                   "f() ! x", "a=(x;;y"})
    EXPECT_FALSE(incomplete_cmd_stack(src)) << src;
}

// The jfsh binary reading `input` as `jfsh -f -i` (PS1 empty): its
// prompts, on stderr, with its output.
str run_interactive(strv input) {
  TempDir dir;
  test::InDir in{dir.path};
  Shell sh;
  sh.params.assign("T", test::sf::canonical(dir.path).string(), PM_SCALAR);
  str cmd = "cd $T; env -i PATH=/usr/bin:/bin PS1= HOME=$T " + str(JFSH_BINARY)
          + " --norouter -f -i 2>&1 <<'EOF'\n" + str(input) + "EOF\n";
  return sh.run(cmd).out;
}

// PS2's %_ (and %^, the other way round) in an interactive shell, where
// each line is read; zsh prints the same but for its PROMPT_SP.
TEST(ParserLeftoversM20x, Ps2ShowsTheCmdStack) {
  EXPECT_EQ(run_interactive("PS2='<%_>'\n"
                            "if true\n"
                            "then for x in a\n"
                            "do echo \"a\n"
                            "$(( 1 +\n"
                            "2 )) $(print b\n"
                            ")\"\n"
                            "done\n"
                            "fi\n"),
            "<if><then for><then for dquote><then for dquote mathsubst>"
            "<then for dquote cmdsubst><then for><then>a\n3 b\n");
  EXPECT_EQ(run_interactive("PS2='<%^>'\n"
                            "{ echo `echo c\n"
                            "` &&\n"
                            "echo d; }\n"),
            "<bquote cursh><cmdand cursh>c\nd\n");
  EXPECT_EQ(run_interactive("PS2='<%_>'\n"
                            "cat <<E | while read l\n"
                            "x\n"
                            "E\n"
                            "do echo $l; done\n"),
            "<pipe while heredoc><pipe while heredoc><pipe while>x\n");
  // A line ending in a `(` word goes on (zsh reads the `(` on), and the
  // next line is no command of its own but the rest of a bad pattern.
  str out = run_interactive("PS2='<%_>'\necho a (\necho NEXT\n");
  EXPECT_TRUE(out.starts_with("<><>jfsh: bad pattern: (")) << out;
  EXPECT_EQ(out.find("\nNEXT\n"), str::npos) << out;
}

// A process substitution whose commands don't parse takes the rest of the
// input, as a command substitution's do: its error, then the word's.
TEST(ParserLeftoversM20x, ProcessSubstitutionThatDoesntParse) {
  expect("echo a <(echo a; fi) b c d e f g h; echo after", "",
         "jfsh:1: parse error near `fi'\njfsh:1: parse error near `<(echo a; fi) b c d ...'\n",
         1);
  expect("cat < <(fi); echo after", "",
         "jfsh:1: parse error near `fi'\njfsh:1: parse error near `<(fi); echo after'\n", 1);
  expect("echo >(fi) x; echo after", "",
         "jfsh:1: parse error near `fi'\njfsh:1: parse error near `>(fi) x; echo after'\n", 1);
  expect("echo =(fi) x; echo after", "",
         "jfsh:1: parse error near `fi'\njfsh:1: parse error near `=(fi) x; echo after'\n", 1);
  expect("[[ -n <(fi) ]]", "",
         "jfsh:1: parse error near `fi'\njfsh:1: parse error near `<(fi) ]]'\n", 1);
}

// A `$((` that is commands, nested in one read ahead as arithmetic, whose
// `)` a comment (after `;` too) or a here-document holds is parsed, as
// zsh's skipcomm parses it.
TEST(ParserLeftoversM20x, NestedMathCommandsWithACommentOrHereDocument) {
  expect("echo $(( $(echo $((echo 3;#)\n) | tail -1) ))", "",
         "jfsh:2: parse error near `$(( $(echo $((echo 3...'\n", 1);
  expect("echo $(( $(echo $((cat <<E\n)\nE\n) | tail -1) ))", "",
         "jfsh:4: parse error near `$(( $(echo $((cat <<...'\n", 1);
  expect("echo $(( $(echo $((echo 3 ;# c )\n) | wc -l) ))", "",
         "jfsh:2: parse error near `$(( $(echo $((echo 3...'\n", 1);
  expect("x=$(( $( (echo 3) ) + 1 )); echo $x; y=$(( $((echo 2 # c )\n) ) + 1 )); echo $y",
         "4\n3\n");
}

// `}`, `{name}` or a digit right before `<(…)` or `>(…)` is the start of a
// word, not a token or a redirection: zsh's lexer reads `<(` on in it.
TEST(ParserLeftoversM20x, ProcessSubstitutionAfterABraceOrDigit) {
  expect("f() { print -r -- ${1%%/*} }; f }<(:); f {a}<(:); f {a}>(:); f 2<(:); f 1>(:); "
         "f x}>(:)",
         "}\n{a}\n{a}\n2\n1\nx}\n");
  expect("print -rl -- ${(z):-\"{ a }<(b)\"} ${(z):-\"echo }<(b) {a}<(c) 2>(d)\"}",
         "{\na\n}<(b)\necho\n}<(b)\n{a}<(c)\n2>(d)\n");
  // (Still a redirection with a blank or another operator after it.)
  expect("print {a}< /dev/null; print ${+a}; print 2< /dev/null", "\n1\n\n");
}

// An array's elements are words between separators, checked as the
// assignment is parsed (zsh's par_nl_wordlist): in a function's body too.
TEST(ParserLeftoversM20x, ArraySeparatorsCheckedWhenParsed) {
  expect("f() { a=(x;;y) }; echo not reached", "", "jfsh:1: parse error near `;;'\n", 1);
  expect("f() { a=(x&y) }; echo not reached", "", "jfsh:1: parse error near `&'\n", 1);
  expect("a=(x;y) b=(c\nd); print -r -- $a $b", "x y c d\n");
  // (Named by the bad token's own line.)
  expect("a=(x;;\ny\nz)", "", "jfsh:1: parse error near `;;'\n", 1);
  // (Named by zsh's token.)
  expect("a=(x &! y)", "", "jfsh:1: parse error near `&|'\n", 1);
  expect("a=(x 2>y z)", "", "jfsh:1: parse error near `>'\n", 1);
  expect("echo 1\na=(x &\ny)", "", "jfsh:2: parse error near `&'\n", 1);
  expect("a=(x <<E\nE\n)", "", "jfsh:1: parse error near `<<'\n", 1);
  expect("a=(x\ny |\nz\nw)", "", "jfsh:2: parse error near `|'\n", 1);
  expect("f() {\na=(x\n;; y\nz)\n}", "", "jfsh:3: parse error near `;;'\n", 1);
}

// A list ends at a token no command starts with; `if` reads past it, so
// the error names what follows (zsh's par_if).
TEST(ParserLeftoversM20x, IfReadsPastATokenThatEndsTheList) {
  expect("if true; then |; fi", "", "jfsh:1: parse error near `fi'\n", 1);
  expect("if true; then echo a; elif true; then echo |; fi", "",
         "jfsh:1: parse error near `fi'\n", 1);
  expect("if true\nthen\n |\nfi", "", "jfsh:4: parse error near `fi'\n", 1);
  expect("while true; do |; done", "", "jfsh:1: parse error near `|'\n", 1);
  expect("if true; then; & fi", "", "jfsh:1: parse error near `&'\n", 1);
  expect("if true; then echo a && || echo b; fi", "", "jfsh:1: parse error near `echo'\n", 1);
  expect("echo a &&\n|| echo b", "", "jfsh:2: parse error near `||'\n", 1);
}

// A redirection without its target: zsh's par_redir names what came
// instead, at the end of the input the operator.
TEST(ParserLeftoversM20x, RedirectionWithoutATarget) {
  expect("echo >", "", "jfsh:1: parse error near `>'\n", 1);
  expect("echo 2>", "", "jfsh:1: parse error near `>'\n", 1);
  expect("echo > ;", "", "jfsh:1: parse error near `;'\n", 1);
  expect("cat < )", "", "jfsh:1: parse error near `)'\n", 1);
  // (By zsh's token for the spelling.)
  expect("echo >&!", "", "jfsh:1: parse error near `&>|'\n", 1);
  expect("echo &>>", "", "jfsh:1: parse error near `>>&'\n", 1);
  expect("echo &>>!", "", "jfsh:1: parse error near `>>&|'\n", 1);
}

// A short body after `()` that no command starts: zsh counts the lines from
// the `()`, so the error has no line on the first; a `{ … }` body around
// adds its own line.
TEST(ParserLeftoversM20x, ShortFunctionBodyErrorLine) {
  expect("eval \"f() ! true\"; echo $?", "1\n", "(eval): parse error near `!'\n");
  expect("eval \"f()\n\n ! true\"; echo $?", "1\n", "(eval):2: parse error near `!'\n");
  expect("eval \"f() fi\"; echo $?", "1\n", "(eval): parse error near `fi'\n");
  expect("eval \"f() nocorrect\"; echo $?", "1\n", "(eval): parse error near `nocorrect'\n");
  expect("eval \"f() nocorrect\n\"; echo $?", "1\n", "(eval):1: parse error near `\\n'\n");
  expect("f() {\ncat x()\n}", "", "jfsh:2: parse error near `}'\n", 1);
  expect("echo a\nf() {\n\ncat x() ! }", "", "jfsh:2: parse error near `!'\n", 1);
  expect("f() { g() { h() ! }; }", "", "jfsh:1: parse error near `!'\n", 1);
  expect("eval \"f() ;\"; echo $?", "1\n", "(eval): parse error near `;'\n");
  expect("eval \"f() >\"; echo $?", "1\n", "(eval): parse error near `>'\n");
  expect("eval \"f() echo >\"; echo $?", "1\n", "(eval):1: parse error near `>'\n");
  expect("f() {\ng() >\n}", "", "jfsh:2: parse error near `\\n'\n", 1);
  expect("eval \"f() nocorrect >\"; echo $?", "1\n", "(eval): parse error near `>'\n");
  // Only the body's own first redirection: a later one, or one in a
  // command inside it, keeps the file's line.
  expect("f() >x >", "", "jfsh:1: parse error near `>'\n", 1);
  expect("f() >x 2>", "", "jfsh:1: parse error near `>'\n", 1);
  expect("f() >x { echo a; > }", "", "jfsh:1: parse error near `}'\n", 1);
  expect("f() >x ( > )", "", "jfsh:1: parse error near `)'\n", 1);
  expect("f() >x if true; then >; fi", "", "jfsh:1: parse error near `;'\n", 1);
  expect("f() ( > )", "", "jfsh:1: parse error near `)'\n", 1);
  expect("f() >x { g() > }", "", "jfsh:1: parse error near `}'\n", 1);
  expect("f() >x {\necho a\n> }", "", "jfsh:3: parse error near `}'\n", 1);
  expect("echo 1\nf() >x { echo; > ; }", "", "jfsh:2: parse error near `;'\n", 1);
  expect("f() ( g() ! )", "", "jfsh:1: parse error near `!'\n", 1);
  // A definition inside: zsh's lineno arithmetic over the bodies (a
  // par_cmd that read redirections returns, and its body's line is added).
  expect("f() >x g() !", "", "jfsh:1: parse error near `!'\n", 1);
  expect("f() g() >x h() !", "", "jfsh:1: parse error near `!'\n", 1);
  expect("echo 1\nf() >x g() !", "", "jfsh:2: parse error near `!'\n", 1);
  expect("f() >x g()\n!", "", "jfsh:2: parse error near `!'\n", 1);
  expect("f() >x g() >", "", "jfsh:1: parse error near `>'\n", 1);
  expect("f() g() >x >", "", "jfsh:1: parse error near `>'\n", 1);
  expect("f() nocorrect >x g() !", "", "jfsh: parse error near `!'\n", 1);
  expect("f() x=(a;;b)", "", "jfsh: parse error near `;;'\n", 1);
  expect("f() g() { > }", "", "jfsh: parse error near `}'\n", 1);
  expect("h() f() {\nfi\n}", "", "jfsh:1: parse error near `fi'\n", 1);
  expect("() f() ( | )", "", "jfsh:1: parse error near `|'\n", 1);
  expect("function f f() while true; do g() >; done", "", "jfsh:1: parse error near `;'\n", 1);
  // Only a definition that is the body's own command tells it how its
  // `{ … }` body failed (a `function` one, or one inside a command, not).
  struct Case {
    strv src;
    strv err;
  };
  for (auto [src, err] : {
           Case{"f() g() function h { fi }", "jfsh:1:"},
           Case{"f() g() function h {\nfi\n}", "jfsh:2:"},
           Case{"echo 1\nf() g() function h {\nfi }", "jfsh:3:"},
           Case{"k() {\nf() g() function h { fi }\n}", "jfsh:2:"},
           Case{"g() f() >x () { fi }", "jfsh:1:"},
           Case{"g() f() if true; then () { fi }; fi", "jfsh:1:"},
           Case{"k() g() f() ( function h {\nfi\n} )", "jfsh:2:"},
           Case{"g() f() 2>x function h {\nfi\n}", "jfsh:2:"},
           Case{"k() g() function f { h() { fi } }", "jfsh:1:"},
           Case{"g() f() () { fi }", "jfsh:"},
           Case{"g() f() { function h {\nfi } }", "jfsh:1:"},
       })
    expect(src, "", str(err) + " parse error near `fi'\n", 1);
}

// `in` is reserved only where `for` and `case` look for it.
TEST(ParserLeftoversM20x, InIsACommandWord) {
  expect("in; echo $?", "127\n", "jfsh:1: command not found: in\n");
  expect("f() in; which f", "f () {\n\tin\n}\n");
}

}  // namespace
}  // namespace jfsh
