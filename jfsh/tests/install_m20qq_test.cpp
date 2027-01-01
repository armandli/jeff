// M20 phase 20qq: `cmake --install' (make install) under a prefix other than
// the configured one, moved afterwards: the shell finds its functions, the
// site's and its modules beside itself, however it is called.  And `make
// uninstall', which takes away what the install put there and nothing else.

#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include <shell_fixture.h>

namespace jfsh {
namespace {

using test::Run;
using test::TempDir;
using test::slurp;
namespace sf = s::filesystem;

// Runs the program at `path` as argv[0] `name` in `dir`, with nothing in the
// environment but `envs`.
Run run(const str& path, vec<str> args, const sf::path& dir, vec<str> envs, str name = {}) {
  args.insert(args.begin(), name.empty() ? path : name);
  vec<char*> argv, envp;
  for (auto& a : args) argv.push_back(a.data());
  for (auto& e : envs) envp.push_back(e.data());
  argv.push_back(nullptr);
  envp.push_back(nullptr);
  s::FILE* out = s::tmpfile();
  s::FILE* err = s::tmpfile();
  pid_t pid = ::fork();
  if (pid == 0) {
    ::dup2(::open("/dev/null", O_RDONLY), 0);
    ::dup2(fileno(out), 1);
    ::dup2(fileno(err), 2);
    if (::chdir(dir.c_str()) != 0) _exit(126);
    ::execve(path.c_str(), argv.data(), envp.data());
    _exit(127);
  }
  int st = 0;
  ::waitpid(pid, &st, 0);
  return {WIFEXITED(st) ? WEXITSTATUS(st) : -1, slurp(out), slurp(err)};
}

// Installs this build under `prefix`, below `destdir` when given.
Run try_install(const str& prefix, const sf::path& dir = "/", str destdir = {}) {
  vec<str> envs{"PATH=/usr/bin:/bin"};
  if (not destdir.empty()) envs.push_back("DESTDIR=" + destdir);
  return run(JFSH_CMAKE, {"--install", JFSH_BUILD_TREE, "--prefix", prefix}, dir, envs);
}

void install(const sf::path& prefix, str destdir = {}) {
  auto r = try_install(prefix.string(), "/", s::move(destdir));
  ASSERT_EQ(r.rc, 0) << r.err;
}

Run uninstall(const str& prefix, const sf::path& dir = "/", const str& destdir = {}) {
  return run(JFSH_CMAKE, {"-DPREFIX=" + prefix, "-P", JFSH_SOURCE_TREE "/cmake/Uninstall.cmake"},
             dir, {"PATH=/usr/bin:/bin", "DESTDIR=" + destdir});
}

str contents(const sf::path& file) {
  s::ifstream in{file};
  return {s::istreambuf_iterator<char>{in}, {}};
}

// The files below `dir`, sorted.
vec<str> files(const sf::path& dir) {
  vec<str> names;
  for (const auto& e : sf::recursive_directory_iterator(dir))
    if (not e.is_directory()) names.push_back(sf::relative(e.path(), dir).string());
  s::sort(names.begin(), names.end());
  return names;
}

constexpr const char* DIRS = "print -rl -- $fpath $module_path";

str dirs_of(const str& prefix) {
  return prefix + "/share/jfsh/site-functions\n" + prefix + "/share/jfsh/functions\n"
       + prefix + "/lib/jfsh\n";
}

TEST(InstallM20qq, FindsItsFilesWhereverItIs) {
  TempDir tmp;
  sf::path root = sf::canonical(tmp.path);   // (/var is a link on macOS)
  install(root / "first");
  sf::rename(root / "first", root / "moved");
  const str prefix = (root / "moved").string(), jfsh = prefix + "/bin/jfsh";
  const vec<str> envs{"PATH=/usr/bin:/bin", "HOME=" + root.string(), "TERM=dumb"};
  auto dirs = [&](const str& path, vec<str> args, str name = {}) {
    auto r = run(path, s::move(args), root, envs, s::move(name));
    EXPECT_EQ(r.err, "") << path;
    return r.out;
  };
  EXPECT_EQ(dirs(jfsh, {"-fc", DIRS}), dirs_of(prefix));
  // By a relative path, through symlinks, and found in $PATH.
  EXPECT_EQ(dirs("moved/bin/../bin/jfsh", {"-fc", DIRS}), dirs_of(prefix));
  sf::create_directory(root / "links");
  sf::create_symlink("../moved/bin/jfsh", root / "links" / "jfsh");
  sf::create_symlink("links/jfsh", root / "again");
  EXPECT_EQ(dirs((root / "again").string(), {"-fc", DIRS}), dirs_of(prefix));
  EXPECT_EQ(dirs("/bin/sh", {"-c", "PATH=" + (root / "links").string() + ":$PATH; jfsh -fc '"
                                   + DIRS + "'"}), dirs_of(prefix));
  // argv[0] says nothing: a login shell's, or a lie.
  EXPECT_EQ(dirs(jfsh, {"-fc", DIRS}, "-jfsh"), dirs_of(prefix));
  EXPECT_EQ(dirs(jfsh, {"-fc", DIRS}, "/nowhere/bin/jfsh"), dirs_of(prefix));
  // $FPATH, when given, stays.
  EXPECT_EQ(dirs("/usr/bin/env", {"FPATH=/q", jfsh, "-fc", DIRS}), "/q\n" + prefix + "/lib/jfsh\n");
  // The completion system runs from there.
  EXPECT_EQ(dirs(jfsh, {"-fc", "autoload -Uz compinit; compinit -u -d $HOME/dump; "
                               "print $(( $#_comps > 1000 )) $functions_source[compinit]; "
                               "autoload +X _git; print $functions_source[_git]"}),
            "1 " + prefix + "/share/jfsh/functions/compinit\n"
            + prefix + "/share/jfsh/functions/_git\n");
  for (const char* file : {"/bin/zsh-compat-check", "/share/doc/jfsh/LICENSE",
                           "/share/doc/jfsh/LICENCE.zsh", "/share/doc/jfsh/completion-compat.md",
                           "/share/man/man1/jfsh.1"})
    EXPECT_TRUE(sf::exists(prefix + file)) << file;
}

// A jfsh with no library beside it uses the configured prefix's, not the
// source tree's, which is for the build tree's own (as the tests run it).
TEST(InstallM20qq, WithoutItsFilesTheConfiguredPrefix) {
  TempDir tmp;
  const vec<str> envs{"PATH=/usr/bin:/bin", "HOME=" + tmp.path.string()};
  const str built = str(JFSH_PREFIX) + "/share/jfsh/site-functions\n"
                  + JFSH_SOURCE_TREE + "/share/jfsh/functions\n" + JFSH_PREFIX + "/lib/jfsh\n";
  EXPECT_EQ(run(JFSH_BINARY, {"-fc", DIRS}, "/", envs).out, built);
  for (const char* dir : {"bin", "sbin"}) {
    sf::create_directory(tmp.path / dir);
    sf::copy_file(JFSH_BINARY, tmp.path / dir / "jfsh");
    EXPECT_EQ(run((tmp.path / dir / "jfsh").string(), {"-fc", DIRS}, "/", envs).out,
              dirs_of(JFSH_PREFIX)) << dir;
  }
}

TEST(InstallM20qq, UninstallTakesOnlyWhatTheInstallPut) {
  TempDir tmp;
  const sf::path stage = tmp.path / "a stage", prefix = stage / "opt/jfsh";
  install("/opt/jfsh", stage.string());
  install("/opt/jfsh", stage.string());   // (a second one lists the files once)
  { s::ofstream{prefix / "bin/other"} << "x"; }
  sf::create_directories(prefix / "share/jfsh/site-functions");
  { s::ofstream{prefix / "share/jfsh/site-functions/mine"} << "x"; }
  auto uninstall = [&](const str& where) {
    return jfsh::uninstall(where, "/", stage.string());
  };
  // A list with a line that isn't the install's removes nothing outside.
  { s::ofstream{stage / "opt/victim"} << "x"; }
  s::ofstream{prefix / "share/jfsh/install_manifest.txt", s::ios::app}
      << "../victim\n" << (stage / "opt/victim").string() << "\nshare\n";
  // Such lines stay, and are an error.
  EXPECT_NE(uninstall("/opt/jfsh").rc, 0);
  EXPECT_EQ(files(stage), (vec<str>{"opt/jfsh/bin/other",
                                    "opt/jfsh/share/jfsh/install_manifest.txt",
                                    "opt/jfsh/share/jfsh/site-functions/mine", "opt/victim"}));
  EXPECT_EQ(contents(prefix / "share/jfsh/install_manifest.txt"),
            "../victim\n" + (stage / "opt/victim").string() + "\nshare\n");
  sf::remove(prefix / "share/jfsh/install_manifest.txt");
  EXPECT_FALSE(sf::exists(prefix / "share/doc/jfsh"));
  EXPECT_FALSE(sf::exists(prefix / "share/jfsh/functions"));
  EXPECT_TRUE(sf::exists(prefix / "bin"));
  // Nothing installed there: an error, nothing done.
  EXPECT_NE(uninstall("/opt/jfsh").rc, 0);
  EXPECT_NE(uninstall("").rc, 0);
}

// A directory of the install that has become a link, to a checkout's say: what
// it leads to isn't the install's.
TEST(InstallM20qq, UninstallFollowsNoLinkOfItsDirectories) {
  TempDir tmp;
  const sf::path prefix = tmp.path / "p", functions = prefix / "share/jfsh/functions";
  install(prefix);
  sf::rename(functions, tmp.path / "checkout");
  sf::create_directory_symlink(tmp.path / "checkout", functions);
  const auto before = files(tmp.path / "checkout");
  ASSERT_GT(before.size(), 1000u);
  auto r = uninstall(prefix.string());
  EXPECT_NE(r.rc, 0);
  EXPECT_NE(r.err.find("link"), str::npos) << r.err;
  EXPECT_EQ(r.err.find("yours to write"), str::npos) << r.err;
  EXPECT_EQ(files(tmp.path / "checkout"), before);
  EXPECT_TRUE(sf::is_symlink(functions));
  EXPECT_FALSE(sf::exists(prefix / "bin/jfsh"));
  // Without the link the rest is as good as gone.
  sf::remove(functions);
  EXPECT_EQ(uninstall(prefix.string()).rc, 0);
  EXPECT_EQ(files(prefix), vec<str>{});
  // A link at share/jfsh itself is where the install went.
  sf::create_directories(tmp.path / "elsewhere");
  sf::remove(prefix / "share/jfsh");
  sf::create_directories(prefix / "share");
  sf::create_directory_symlink(tmp.path / "elsewhere", prefix / "share/jfsh");
  install(prefix);
  EXPECT_TRUE(sf::exists(tmp.path / "elsewhere/functions/_git"));
  EXPECT_EQ(uninstall(prefix.string()).rc, 0);
  EXPECT_EQ(files(tmp.path / "elsewhere"), vec<str>{});
}

// The list itself: names beyond ASCII, files outside the prefix, which it
// can't hold, and a list that can't be read.
TEST(InstallM20qq, TheListOfWhatWasInstalled) {
  TempDir tmp;
  const str prefix = (tmp.path / "p").string(), name = "share/j\u00e9/functions/_x";
  const sf::path list = tmp.path / "p/share/jfsh/install_manifest.txt";
  sf::create_directories((tmp.path / "p" / name).parent_path());
  sf::create_directories(list.parent_path());
  { s::ofstream{tmp.path / "p" / name} << "x"; }
  for (int i = 0; i < 2; ++i) {
    auto r = run(JFSH_CMAKE, {"-DCMAKE_INSTALL_PREFIX=" + prefix,
                              "-DCMAKE_INSTALL_MANIFEST_FILES=" + prefix + "/" + name
                              + ";/out/a;/out/b", "-P",
                              JFSH_SOURCE_TREE "/cmake/WriteManifest.cmake"}, "/",
                 {"PATH=/usr/bin:/bin"});
    EXPECT_EQ(r.rc, 0) << r.err;
    EXPECT_NE(r.err.find("/out"), str::npos) << r.err;
    EXPECT_EQ(contents(list), name + "\n");
  }
  if (::geteuid() != 0) {   // (root reads any file)
    sf::permissions(list, sf::perms::none);
    EXPECT_NE(try_install(prefix).rc, 0);
    EXPECT_NE(uninstall(prefix).rc, 0);
    sf::permissions(list, sf::perms::owner_read | sf::perms::owner_write);
    EXPECT_EQ(contents(list), name + "\n");
  }
  EXPECT_EQ(uninstall(prefix).rc, 0);
  EXPECT_EQ(files(tmp.path), vec<str>{});
}

// What can't be removed is an error and stays listed, for a later run.
TEST(InstallM20qq, UninstallKeepsTheListOfWhatItCouldNotRemove) {
  if (::geteuid() == 0) GTEST_SKIP() << "root may write to any directory";
  TempDir tmp;
  const sf::path prefix = tmp.path / "p", list = prefix / "share/jfsh/install_manifest.txt";
  install(prefix);
  const auto writable = sf::perms::owner_write;
  sf::permissions(prefix / "bin", writable, sf::perm_options::remove);
  for (int i = 0; i < 2; ++i) {
    auto r = uninstall(prefix.string());
    EXPECT_NE(r.rc, 0);
    EXPECT_NE(r.err.find("(bin/jfsh"), str::npos) << r.err;
    EXPECT_EQ(r.out.find("1209 files removed"), str::npos) << r.out;
    EXPECT_EQ(files(prefix), (vec<str>{"bin/jfsh", "bin/zsh-compat-check",
                                       "share/jfsh/install_manifest.txt"}));
  }
  EXPECT_EQ(contents(list), "bin/jfsh\nbin/zsh-compat-check\n");
  sf::permissions(prefix / "bin", writable, sf::perm_options::add);
  auto r = uninstall(prefix.string());
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_NE(r.out.find("2 files removed"), str::npos) << r.out;
  EXPECT_EQ(files(prefix), vec<str>{});
  // A list of nothing is no uninstall.
  sf::create_directories(list.parent_path());
  { s::ofstream{list} << "\n"; }
  EXPECT_NE(uninstall(prefix.string()).rc, 0);
  EXPECT_TRUE(sf::exists(list));
}

// A relative prefix is one below the directory the install runs in; one that
// CMake's lists can't hold is refused before anything is copied.
TEST(InstallM20qq, RelativeAndUnusablePrefixes) {
  TempDir tmp;
  auto r = try_install("a/../rel", tmp.path);
  ASSERT_EQ(r.rc, 0) << r.err;
  EXPECT_TRUE(sf::exists(tmp.path / "rel/bin/jfsh"));
  r = uninstall("rel", tmp.path);
  EXPECT_EQ(r.rc, 0) << r.err;
  EXPECT_EQ(files(tmp.path), vec<str>{});
  for (const char* bad : {"s;t", "x[y", "x]y", "b\\c"}) {
    r = try_install((tmp.path / bad).string());
    EXPECT_NE(r.rc, 0) << bad;
    EXPECT_NE(r.err.find("the prefix may not have"), str::npos) << r.err;
    EXPECT_EQ(files(tmp.path), vec<str>{}) << bad;
  }
}

}  // namespace
}  // namespace jfsh
