#!/usr/bin/env bash
set -euo pipefail

# Add user to cdrom group so that FUSE3 can access CD-ROM devices
sudo groupadd -f cdrom
sudo usermod -aG cdrom ${USER}

# Install base tools
sudo apt-get update
sudo apt-get install -y wget gnupg ripgrep poppler-utils cmake ninja-build gdb \
  valgrind build-essential software-properties-common libgtest-dev gitleaks

# gdb と一緒に入る libdebuginfod-common は、ログインのたびに DEBUGINFOD_URLS へ
# debuginfod.ubuntu.com を入れる。llvm-symbolizer（sanitizer が自動で起動する）は
# これに従って確認なしで外部へ問い合わせるので、URL のファイルを消して止める。
sudo rm -f /etc/debuginfod/elfutils.urls

# Install FUSE3, attr, fio and lsscsi for testing
sudo apt-get install -y libfuse3-dev fuse3 attr fio lsscsi

# Add LLVM 20 repository
wget -qO /tmp/llvm.sh https://apt.llvm.org/llvm.sh
chmod +x /tmp/llvm.sh
sudo /tmp/llvm.sh 20

# Install LLVM 20 tools
sudo apt-get install -y \
  clang-20 \
  clang-tidy-20 \
  clang-format-20 \
  clang-tools-20 \
  lld-20 \
  libclang-20-dev
# clang-tools-20: clang-query を含む。structural-coverage スキルの計装漏れ検知ゲートが
# 論理演算子を AST で数えるのに使う(字句では `T&&` と区別できないため)。

# Create unversioned symlinks
sudo update-alternatives --install /usr/bin/clang   clang   /usr/bin/clang-20   100
sudo update-alternatives --install /usr/bin/clang++ clang++ /usr/bin/clang++-20 100
sudo update-alternatives --install /usr/bin/clang-format clang-format /usr/bin/clang-format-20 100
sudo update-alternatives --install /usr/bin/clang-tidy   clang-tidy   /usr/bin/clang-tidy-20   100
sudo update-alternatives --install /usr/bin/llvm-cov      llvm-cov      /usr/bin/llvm-cov-20      100
sudo update-alternatives --install /usr/bin/llvm-profdata llvm-profdata /usr/bin/llvm-profdata-20 100
sudo update-alternatives --install /usr/bin/clang-query   clang-query   /usr/bin/clang-query-20   100

# Install Python tools via venv
sudo apt-get install -y python3-venv
sudo python3 -m venv /opt/venv
sudo /opt/venv/bin/pip install \
  pre-commit \
  pyyaml
# pyyaml: structural-coverage スキルが .structural-coverage-config.yaml を読むのに使う
# (pre-commit の推移的依存としても入るが、偶然の同梱に依存しないよう明示する)

# Add venv to PATH system-wide
echo 'export PATH="/opt/venv/bin:$PATH"' | sudo tee /etc/profile.d/venv.sh

# Configure npm prefix to user-writable directory so Claude Code can self-update
mkdir -p "$HOME/.npm-global"
npm config set prefix "$HOME/.npm-global"
echo "export PATH=\"$HOME/.npm-global/bin:\$PATH\"" | sudo tee /etc/profile.d/npm-user.sh

# Reinstall Claude Code to user-writable prefix so auto-update works
npm install -g @anthropic-ai/claude-code

# Install git hooks
/opt/venv/bin/pre-commit install

# Install CJK fonts for Markdown Preview Enhanced (Mermaid diagrams with Japanese text)
sudo apt-get install -y fonts-noto-cjk

# Install Chrome for Markdown Preview Enhanced
wget -qO /tmp/google-chrome.deb https://dl.google.com/linux/direct/google-chrome-stable_current_amd64.deb
sudo apt-get install -y /tmp/google-chrome.deb
rm /tmp/google-chrome.deb
