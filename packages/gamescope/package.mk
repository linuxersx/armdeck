# SPDX-License-Identifier: GPL-2.0
# ArmDeck package metadata (LibreELEC/Lakka package.mk style)
PKG_NAME="gamescope"
PKG_VERSION="local"
PKG_BUILD="yes"
PKG_INSTALL="yes"
# taiji installs wlroots0.20/lib package files before gamescope copies its runtime bundle
PKG_DEPENDS_TARGET="taiji"
