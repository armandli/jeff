// M20 phase 20rr: the manual page, share/man/man1/jfsh.1.  Its synopsis and
// options are the program's own --help (`make man-regen' puts them there),
// and its lists of builtins are checked against the shell's.

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

#include <jfsh/exec/invocation.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Shell;

constexpr const char* PAGE = JFSH_SOURCE_TREE "/share/man/man1/jfsh.1";

str read_page() {
  s::ifstream in{PAGE};
  return {s::istreambuf_iterator<char>{in}, {}};
}

vec<str> lines_of(const str& text) {
  vec<str> lines;
  s::istringstream in{text};
  for (str line; s::getline(in, line);) lines.push_back(line);
  return lines;
}

// Text as a page has it: nothing roff would take for its own, in ASCII.
str roff(strv text) {
  static constexpr s::pair<strv, strv> SPECIAL[] = {
    {"±", "\\(+-"}, {"…", "..."}, {"\\", "\\e"}, {"-", "\\-"}, {"~", "\\(ti"}, {"^", "\\(ha"}};
  str out;
  while (not text.empty()) {
    auto at = s::find_if(s::begin(SPECIAL), s::end(SPECIAL),
                         [&](const auto& e) { return text.starts_with(e.first); });
    if (at != s::end(SPECIAL)) {
      out += at->second;
      text.remove_prefix(at->first.size());
    } else {
      out += text[0];
      text.remove_prefix(1);
    }
  }
  return out;
}

// An option as --help has it, `-o NAME, +o NAME`: what is to be typed in
// bold, what stands for something else, in capitals, in italics.
str option_tag(strv text) {
  str out;
  for (s::size_t i = 0; i < text.size();) {
    auto upper = [&](s::size_t k) { return s::isupper(static_cast<unsigned char>(text[k])) != 0; };
    bool stands = upper(i);
    s::size_t end = i;
    while (end < text.size() and upper(end) == stands) ++end;
    out += (stands ? "\\fI" : "\\fB") + roff(text.substr(i, end - i)) + "\\fP";
    i = end;
  }
  return out;
}

// The page's two generated blocks, from the usage text: a heading for a
// line that ends in a colon, an entry for an option's.
s::map<str, str> blocks() {
  s::map<str, str> out;
  const str program = "Usage: jfsh ";
  for (const str& line : lines_of(invocation_usage("jfsh"))) {
    str& options = out["options"];
    if (line.starts_with(program)) {
      out["synopsis"] = ".B jfsh\n" + roff(strv(line).substr(program.size())) + "\n";
    } else if (line.ends_with(':')) {
      options += ".SS " + roff(strv(line).substr(0, line.size() - 1)) + "\n";
    } else {
      s::size_t tag = line.find_first_not_of(' '), gap = line.find("  ", tag);
      s::size_t text = line.find_first_not_of(' ', gap);
      EXPECT_TRUE(line.starts_with("  -") and text != str::npos) << "not an option: " << line;
      if (text == str::npos) continue;
      options += ".TP\n" + option_tag(strv(line).substr(tag, gap - tag)) + "\n"
               + roff(strv(line).substr(text)) + "\n";
    }
  }
  return out;
}

TEST(ManM20rr, OptionsAreTheUsageTexts) {
  str page = read_page();
  ASSERT_FALSE(page.empty()) << PAGE;
  str made = page;
  for (const auto& [name, text] : blocks()) {
    const str start = ".\\\" generated: " + name + "\n", end = ".\\\" end\n";
    auto from = made.find(start);
    ASSERT_NE(from, str::npos) << name;
    from += start.size();
    auto to = made.find(end, from);
    ASSERT_NE(to, str::npos) << name;
    made.replace(from, to - from, text);
  }
  if (const char* regen = s::getenv("JFSH_MAN_REGEN"); regen and *regen) {
    s::ofstream{PAGE} << made;
    return;
  }
  EXPECT_EQ(page, made) << "make man-regen puts --help into the page";
  EXPECT_NE(page.find("\"jfsh " JFSH_TEST_VERSION "\""), str::npos) << "the version in .TH";
}

// The entries (.TP, .B name, text) from `from` to `to`.
s::map<str, str> entries(strv from, strv to) {
  str page = read_page();
  auto a = page.find(from), b = page.find(to, a);
  s::map<str, str> out;
  auto lines = lines_of(page.substr(a, b - a));
  for (s::size_t i = 0; i + 2 < lines.size(); ++i) {
    if (not lines[i].starts_with(".TP")) continue;
    EXPECT_TRUE(lines[i + 1].starts_with(".B ")) << lines[i + 1];
    str name = lines[i + 1].substr(3);
    if (name == "\\-") name = "-";
    EXPECT_TRUE(out.emplace(name, lines[i + 2]).second) << name << " is there twice";
  }
  return out;
}

TEST(ManM20rr, BuiltinsAreTheShells) {
  Shell sh;
  auto r = sh.run("print -rl -- ${(ok)builtins}");
  vec<str> listed;
  for (const auto& [name, text] : entries(".SH BUILTINS", ".SS After zmodload")) {
    listed.push_back(name);
    EXPECT_TRUE(text[0] != '.' and text.size() < 72) << name << ": " << text;
  }
  EXPECT_EQ(listed, lines_of(r.out));
}

TEST(ManM20rr, ModulesBuiltins) {
  for (auto [module, text] : entries(".SS After zmodload", ".SH EXIT STATUS")) {
    Shell sh;
    vec<str> names;
    str all;
    for (char c : text)
      if (c != '\\' and c != ',') all += c;
    bool zf = false;
    if (auto and_each = all.find(" and each with zf_"); and_each != str::npos) {
      all.resize(and_each);
      zf = true;
    }
    s::istringstream in{all};
    for (str name; in >> name;) {
      names.push_back(name);
      if (zf) names.push_back("zf_" + name);
    }
    s::sort(names.begin(), names.end());
    auto r = sh.run("zmodload " + module + " >/dev/null && zmodload -lF " + module
                    + " | sed -n 's/^+b://p' | LC_ALL=C sort");
    EXPECT_EQ(r.err, "") << module;
    EXPECT_EQ(names, lines_of(r.out)) << module;
  }
}

// What a page installed on any machine mustn't have, and what its readers
// (groff, mandoc) want.
TEST(ManM20rr, IsASoundPage) {
  str page = read_page();
  for (strv bad : {JFSH_SOURCE_TREE, JFSH_BUILD_TREE, "\t", " \n", "\n\n"})
    EXPECT_EQ(page.find(bad), str::npos) << bad;
  EXPECT_TRUE(s::all_of(page.begin(), page.end(), [](char c) { return c > 0; })) << "not ASCII";
  str command;
  if (::access("/usr/bin/mandoc", X_OK) == 0)
    command = "/usr/bin/mandoc -T lint -W warning " + str(PAGE);
  else if (::access("/usr/bin/groff", X_OK) == 0)
    command = "/usr/bin/groff -man -ww -z " + str(PAGE);
  if (command.empty()) return;
  s::FILE* f = ::popen((command + " 2>&1").c_str(), "r");
  str said;
  for (char b[512]; s::size_t n = s::fread(b, 1, sizeof b, f);) said.append(b, n);
  EXPECT_EQ(::pclose(f), 0) << command;
  EXPECT_EQ(said, "") << command;
}

}  // namespace
}  // namespace jfsh
