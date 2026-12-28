# An RPL network whose nodes can be told to overflow their stack; used by
# configs/test-stack-overflow-network.yaml. One image for every role: nodes
# 1, 11 and 21 are roots. It needs the fault reports and the MPU protection of
# Contiki-NG (see PROVENANCE.md of the boards).
#   make TARGET=cc2538dk CONTIKI=... fault-node
#   make TARGET=nrf BOARD=nrf52840/dk CONTIKI=... fault-node
#   make TARGET=nrf BOARD=nrf54l15/dk CONTIKI=... fault-node
CONTIKI_PROJECT = fault-node
all: $(CONTIKI_PROJECT)
CONTIKI ?= ../../../../contiki-ng
# No paths of the build machine in the images.
CFLAGS += -ffile-prefix-map=$(abspath $(CONTIKI))/=
include $(CONTIKI)/Makefile.include
