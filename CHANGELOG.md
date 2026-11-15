<!--
SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
SPDX-License-Identifier: Apache-2.0
-->

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

### Added

- Build system and an empty driver module: `devs-lan865x.so` loads into
  io-sock and creates the `lan865x0` interface, with its MAC address
  taken from an io-sock configuration file. It does not talk to the chip
  yet.
- Host unit tests for the TC6 header and footer encoding (`make check`).
- TC6 register access through control transactions, with protected
  mode, tested on the host against a simulated LAN8650/1. The driver
  does not use it yet.

[unreleased]: https://github.com/rahuljeyaraj/qnx-t1s/commits/main
