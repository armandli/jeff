#!/bin/sh
# Fetches the real-world .zshrc corpus (M20 phase 20b) at pinned commits
# into a directory outside the source tree (default build/realworld):
# oh-my-zsh, prezto (with the submodules its default modules load),
# powerlevel10k, and starship's zsh integration script (src/init/
# starship.zsh and its licence only: the starship program is the stand-in
# jfsh/tests/realworld/starship, nothing is built or downloaded to run).
# The frameworks are public GitHub repositories, cloned read-only; the
# driver (realworld.py) copies them into its scratch tree without their
# .git, so the clones are never written to.  Run again to bring an
# existing corpus to the pins; a directory already at its pin is left
# alone.  Each project's licence is in its clone.
#
#   jfsh/tests/realworld/fetch.sh [DIR]
set -eu

OMZ_REPO=https://github.com/ohmyzsh/ohmyzsh
OMZ_PIN=f79c2db60460731cf79b10e7e05a86e4cb7726b9            # master, 2026-12-07
PREZTO_REPO=https://github.com/sorin-ionescu/prezto
PREZTO_PIN=a7c61670c3492358bfe1dd793cb891987bbb4f49         # master, 2026-11-19
P10K_REPO=https://github.com/romkatv/powerlevel10k
P10K_PIN=50a35cc8d9f1488d18fb8aea6cddcfc31189cc9f           # tag v1.21.0
STARSHIP_REPO=https://github.com/starship/starship
STARSHIP_PIN=ba231256ab937d08262f9081103eae88081d343f       # tag v1.28.0

# The submodules prezto's default zpreztorc loads (completion's
# zsh-completions, history-substring-search, and the prompt module's:
# zsh-async for the sorin prompt and the themes promptinit lists), at the
# commits prezto's pin records.  (Not autosuggestions, syntax-highlighting
# or fasd, which the default modules don't load.)
PREZTO_SUBMODULES="modules/completion/external modules/history-substring-search/external
modules/prompt/external/async modules/prompt/external/agnoster
modules/prompt/external/powerline modules/prompt/external/pure
modules/prompt/external/powerlevel10k"

dir=${1:-$(cd "$(dirname "$0")/../../.." && pwd)/build/realworld}
mkdir -p "$dir"
cd "$dir"

# fetch NAME REPO PIN [SPARSE-PATHS]: a shallow checkout of PIN in NAME.
fetch() {
  name=$1 repo=$2 pin=$3 sparse=${4:-}
  if [ -d "$name/.git" ] && [ "$(git -C "$name" rev-parse HEAD 2>/dev/null)" = "$pin" ]; then
    echo "$name: at $pin"
    return
  fi
  rm -rf "$name"
  mkdir "$name"
  git -C "$name" init -q
  git -C "$name" remote add origin "$repo"
  if [ -n "$sparse" ]; then
    git -C "$name" config core.sparseCheckout true
    printf '%s\n' $sparse > "$name/.git/info/sparse-checkout"
  fi
  git -C "$name" fetch -q --depth 1 ${sparse:+--filter=blob:none} origin "$pin"
  git -C "$name" -c advice.detachedHead=false checkout -q FETCH_HEAD
  got=$(git -C "$name" rev-parse HEAD)
  if [ "$got" != "$pin" ]; then
    echo "$name: got $got, want $pin" >&2
    exit 1
  fi
  echo "$name: fetched $pin"
}

fetch ohmyzsh "$OMZ_REPO" "$OMZ_PIN"
fetch prezto "$PREZTO_REPO" "$PREZTO_PIN"
for m in $PREZTO_SUBMODULES; do
  git -C prezto submodule update -q --init --depth 1 -- "$m"
done
echo "prezto: submodules $(echo $PREZTO_SUBMODULES)"
fetch powerlevel10k "$P10K_REPO" "$P10K_PIN"
fetch starship "$STARSHIP_REPO" "$STARSHIP_PIN" "/src/init/starship.zsh /LICENSE"

# The driver checks this against the pins it was written for.
cat > PINS <<PINS
ohmyzsh $OMZ_PIN
prezto $PREZTO_PIN
powerlevel10k $P10K_PIN
starship $STARSHIP_PIN
PINS
echo "corpus in $dir"
