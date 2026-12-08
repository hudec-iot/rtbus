# SPDX-License-Identifier: MPL-2.0

JLINK_DOCKER_NETWORK ?= host
JLINK_RTT_LIBRARY ?= /opt/segger/jlink/libjlinkarm.so
JLINK_RTT_SEARCH_RANGES ?= 0x20000000 0x10000
# Optional exact address from the map of the firmware currently on the board.
JLINK_RTT_ADDRESS ?=
JLINK_CAPTURE_LOG ?= rtbus-wba65-capture.jlinklog
JLINK_CAPTURE_EXE ?= C:/Program Files/SEGGER/JLink/JLink.exe
JLINK_CAPTURE_COMMANDS = "h"$(1)"regs"$(1)"mem32 0xE000ED28 2"$(1)"mem32 0xE000ED34 2"$(1)"mem32 0x40022020 8"
JLINK_IP_ARG = $(if $(strip $(JLINK_IP)),-IP "$(JLINK_IP)")
comma := ,

JLINK_CAPTURE_POWERSHELL = $$ErrorActionPreference = 'Stop'; \
	$$script = [IO.Path]::GetTempFileName(); try { \
	Set-Content -LiteralPath $$script -Encoding ascii -Value @($(call JLINK_CAPTURE_COMMANDS,$(comma)),"exit"); \
	$$ErrorActionPreference = 'Continue'; \
	& "$(JLINK_CAPTURE_EXE)" -device "$(JLINK_TARGET)" -if "$(JLINK_IF)" -speed "$(JLINK_SPEED)" $(JLINK_IP_ARG) -AutoConnect 1 -NoGui 1 -ExitOnError 1 -CommanderScript $$script 2>&1 | Out-File -LiteralPath "$(JLINK_CAPTURE_LOG)" -Encoding utf8; \
	exit $$LASTEXITCODE; } finally { Remove-Item -LiteralPath $$script }

define jlink_run
	$(DOCKER_RUN_BASE) --network=$(JLINK_DOCKER_NETWORK) $(DOCKER_IMAGE) \
		sh -ec 'test -x "$(JLINK_EXE)"; script=$$(mktemp /tmp/rtbus-jlink.XXXXXX); trap '\''rm -f "$$script"'\'' EXIT HUP INT TERM; printf "%s\n" "ExitOnError 1" $(1) "Exit" > "$$script"; "$(JLINK_EXE)" -device "$(JLINK_TARGET)" -if "$(JLINK_IF)" -speed "$(JLINK_SPEED)" $(JLINK_IP_ARG) -AutoConnect 1 -NoGui 1 -ExitOnError 1 -CommanderScript "$$script"'
endef

# Connect to the remote probe only; do not connect to or reset the MCU.
.PHONY: jlink.connect
jlink.connect: docker.image
	$(DOCKER_RUN_BASE) --network=$(JLINK_DOCKER_NETWORK) $(DOCKER_IMAGE) \
		sh -ec 'test -x "$(JLINK_EXE)"; script=$$(mktemp /tmp/rtbus-jlink-connect.XXXXXX); trap '\''rm -f "$$script"'\'' EXIT HUP INT TERM; printf "ExitOnError 1\nIP %s\nExit\n" "$(JLINK_IP)" > "$$script"; "$(JLINK_EXE)" -AutoConnect 0 -NoGui 1 -ExitOnError 1 -CommanderScript "$$script"'

.PHONY: jlink.erase
jlink.erase: docker.image
	$(call jlink_run,"r" "h" "erase" "r" "g")
	@echo "current time: $$(date +'%Y-%m-%d %H:%M:%S')"

.PHONY: jlink.rttlog
jlink.rttlog: docker.image
	$(DOCKER_RUN_BASE) --network=$(JLINK_DOCKER_NETWORK) $(DOCKER_IMAGE) \
		python3 tools/scripts/jlink_rtt.py --device "$(JLINK_TARGET)" --interface "$(JLINK_IF)" --speed "$(JLINK_SPEED)" --ip "$(JLINK_IP)" --library "$(JLINK_RTT_LIBRARY)" --map "$(RUNTIME_BUILD_DIR)/zephyr/zephyr.map" --search-ranges "$(JLINK_RTT_SEARCH_RANGES)" $(if $(strip $(JLINK_RTT_ADDRESS)),--address "$(JLINK_RTT_ADDRESS)")

.PHONY: jlink.capture
ifeq ($(OS),Windows_NT)
jlink.capture: SHELL := powershell.exe
jlink.capture: .SHELLFLAGS := -NoProfile -NonInteractive -Command
else
jlink.capture: docker.image
endif
jlink.capture:
	$(if $(filter stm32wba65,$(BOARD_PROFILE)),,$(error jlink.capture requires BOARD_PROFILE=stm32wba65))
ifeq ($(OS),Windows_NT)
	@$(JLINK_CAPTURE_POWERSHELL)
else
	$(call jlink_run,$(call JLINK_CAPTURE_COMMANDS,$(SPACE))) > "$(JLINK_CAPTURE_LOG)" 2>&1
endif

.PHONY: jlink.download.runtime
jlink.download.runtime: docker.image
	@test -s "$(dir $(RUNTIME_PACKAGE_IMAGE))$(RUNTIME_JFLASH_HEX)" || { echo "Missing runtime HEX. Rebuild runtime." >&2; exit 1; }
	$(call jlink_run,"r" "h" "loadfile \"$(call docker_path,$(dir $(RUNTIME_PACKAGE_IMAGE))$(RUNTIME_JFLASH_HEX))\"" "r" "g")
	@echo "current time: $$(date +'%Y-%m-%d %H:%M:%S')"

.PHONY: jlink.download.application
jlink.download.application: docker.image
	@test -s "$(APPLICATION_FLASH_DIR)/$(APPLICATION_FLASH_HEX)" || { echo "Missing $(APPLICATION_FLASH_DIR)/$(APPLICATION_FLASH_HEX). Build application with the same BOARD_PROFILE and ARDUINO_SKETCH, or specify APPLICATION_FLASH_DIR and APPLICATION_FLASH_HEX." >&2; exit 1; }
	$(call jlink_run,"r" "h" "loadfile \"$(call docker_path,$(APPLICATION_FLASH_DIR)/$(APPLICATION_FLASH_HEX))\"" "r" "g")
	@echo "current time: $$(date +'%Y-%m-%d %H:%M:%S')"
