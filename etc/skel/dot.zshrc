#   $BlueberryBSD: dot.zshrc, v1.0 2026/12/22 05:01:00 granowski $

# Lines configured by zsh-newuser-install
HISTFILE=~/.histfile
HISTSIZE=10000
SAVEHIST=10000
bindkey -e

# End of lines configured by zsh-newuser-install
# The following lines were added by compinstall
zstyle :compinstall filename '/granowski/.zshrc'

autoload -Uz compinit
compinit
# End of lines added by compinstall

# Begin BlueberryBSD specific additions.
PS1='%D %* %y:%d %# '
