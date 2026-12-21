.DEFAULT_GOAL := all
CXX ?= g++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic -Wno-unused-parameter -Wno-ignored-qualifiers -pthread
INCLUDES += -I./src -I./json/include -I./ubus/include -I./logger/include -I./syslog/include -I./signal/include -I./usage/include
# Generate and include header dependencies for the application and submodule objects.
INCLUDES += -MMD -MP
LIBS += -lubox -lblobmsg_json -lubus
OBJS_DIR := objs
APP_OBJS := $(OBJS_DIR)/snapshots.o $(OBJS_DIR)/main.o $(OBJS_DIR)/monitor.o $(OBJS_DIR)/probes.o $(OBJS_DIR)/neighbor.o $(OBJS_DIR)/arp_keepalive.o
include json/Makefile.inc
include ubus/Makefile.inc
include logger/Makefile.inc
include syslog/Makefile.inc
include signal/Makefile.inc
include uci/Makefile.inc
include common/Makefile.inc
include usage/Makefile.inc

-include $(wildcard $(OBJS_DIR)/*.d)

all: wanguard

$(shell mkdir -p $(OBJS_DIR))

$(OBJS_DIR)/snapshots.o: src/snapshots.cpp src/snapshots.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c -o $@ $<
$(OBJS_DIR)/main.o: src/main.cpp Makefile src/monitor.hpp usage/include/usage.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c -o $@ $<
$(OBJS_DIR)/monitor.o: src/monitor.cpp Makefile src/monitor.hpp src/recovery.hpp src/lifecycle.hpp src/startup.hpp src/periodicity.hpp src/outage_statistics.hpp src/coverage.hpp src/traffic_load.hpp src/config_bootstrap.hpp src/persistent_history.hpp src/arp_keepalive.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c -o $@ $<
$(OBJS_DIR)/probes.o: src/probes.cpp Makefile src/probes.hpp src/dns_wire.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c -o $@ $<
$(OBJS_DIR)/neighbor.o: src/neighbor.cpp Makefile src/neighbor.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c -o $@ $<
$(OBJS_DIR)/arp_keepalive.o: src/arp_keepalive.cpp Makefile src/arp_keepalive.hpp
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c -o $@ $<

wanguard: $(APP_OBJS) $(JSON_OBJS) $(UBUS_OBJS) $(LOGGER_OBJS) $(SYSLOG_OBJS) $(SIGNAL_OBJS) $(UCI_OBJS) $(COMMON_OBJS) $(USAGE_OBJS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) $^ $(LIBS) -o $@

$(OBJS_DIR)/diagnosis-test: tests/diagnosis.cpp src/diagnosis.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ $<

$(OBJS_DIR)/recovery-test: tests/recovery.cpp src/recovery.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ $<

$(OBJS_DIR)/traffic-load-test: tests/traffic_load.cpp src/traffic_load.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ $<

$(OBJS_DIR)/neighbor-test: tests/neighbor.cpp src/neighbor.cpp src/neighbor.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ tests/neighbor.cpp src/neighbor.cpp

$(OBJS_DIR)/lifecycle-test: tests/lifecycle.cpp src/lifecycle.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ $<

$(OBJS_DIR)/startup-test: tests/startup.cpp src/startup.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ $<

$(OBJS_DIR)/periodicity-test: tests/periodicity.cpp src/periodicity.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ $<

$(OBJS_DIR)/outage-statistics-test: tests/outage_statistics.cpp src/outage_statistics.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ $<

$(OBJS_DIR)/snapshots-test: tests/snapshots.cpp $(OBJS_DIR)/snapshots.o $(JSON_OBJS)
	$(CXX) $(CXXFLAGS) -Isrc -Ijson/include -o $@ $^

$(OBJS_DIR)/coverage-test: tests/coverage.cpp src/coverage.hpp json/include/json.hpp $(JSON_OBJS)
	$(CXX) $(CXXFLAGS) -Isrc -Ijson/include -o $@ tests/coverage.cpp $(JSON_OBJS)

$(OBJS_DIR)/config-bootstrap-test: tests/config_bootstrap.cpp src/config_bootstrap.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ $<

$(OBJS_DIR)/arp-keepalive-test: tests/arp_keepalive.cpp src/arp_keepalive.cpp src/arp_keepalive.hpp $(JSON_OBJS)
	$(CXX) $(CXXFLAGS) -Isrc -Ijson/include -pthread -o $@ tests/arp_keepalive.cpp src/arp_keepalive.cpp $(JSON_OBJS)

test-arp-keepalive: $(OBJS_DIR)/arp-keepalive-test
	sh ./tests/arp_keepalive-net.sh $(OBJS_DIR)/arp-keepalive-test

test-migration:
	python3 ./tests/config-migration.py

test-luci:
	node ./tests/luci-render.js
	node ./tests/luci-settings-binding.js
	node ./tests/luci-overview.js

$(OBJS_DIR)/probes-test: tests/probes.cpp src/probes.cpp src/probes.hpp src/dns_wire.hpp
	$(CXX) $(CXXFLAGS) -Isrc -o $@ tests/probes.cpp src/probes.cpp

test: $(OBJS_DIR)/traffic-load-test $(OBJS_DIR)/diagnosis-test $(OBJS_DIR)/probes-test $(OBJS_DIR)/recovery-test $(OBJS_DIR)/neighbor-test $(OBJS_DIR)/lifecycle-test $(OBJS_DIR)/startup-test $(OBJS_DIR)/periodicity-test $(OBJS_DIR)/outage-statistics-test $(OBJS_DIR)/coverage-test $(OBJS_DIR)/config-bootstrap-test $(OBJS_DIR)/snapshots-test
	$(OBJS_DIR)/snapshots-test
	$(OBJS_DIR)/diagnosis-test
	$(OBJS_DIR)/traffic-load-test
	$(OBJS_DIR)/probes-test
	$(OBJS_DIR)/recovery-test
	$(OBJS_DIR)/neighbor-test
	$(OBJS_DIR)/lifecycle-test
	$(OBJS_DIR)/startup-test
	$(OBJS_DIR)/periodicity-test
	$(OBJS_DIR)/outage-statistics-test
	$(OBJS_DIR)/coverage-test
	$(OBJS_DIR)/config-bootstrap-test

clean:
	rm -rf $(OBJS_DIR) wanguard
.PHONY: all clean test test-arp-keepalive test-migration test-luci
