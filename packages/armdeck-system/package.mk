# SPDX-License-Identifier: GPL-2.0
# ArmDeck package metadata (LibreELEC/Lakka package.mk style)
PKG_NAME="armdeck-system"
PKG_VERSION="local"
PKG_BUILD="yes"
PKG_INSTALL="yes"
# taiji-bin owns taiji-compositor.desktop; install taiji first
PKG_DEPENDS_TARGET="taiji"
