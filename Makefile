SHELL = /bin/sh
ifeq ($(origin CXX),default)
  ifeq ($(shell uname -s),Darwin)
    CXX := g++-16
  else
    CXX := g++-15
  endif
endif

PYTHON ?= python3
ARCH ?= native
CXXFLAGS ?= -std=c++23 -O2 -march=$(ARCH) -fopenmp -Wall -Wextra
export CXX CPPFLAGS CXXFLAGS LDFLAGS LDLIBS

THREADS ?= 4
LOOPS ?= 10
SEED ?= 0
SCALES ?= 6 8 10
RESULTS ?= benchmark/results/latest

.PHONY: all benchmark clean
all:
	mkdir -p .build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) main.cpp $(LDFLAGS) $(LDLIBS) -o .build/tc

benchmark:
	$(PYTHON) benchmark/run.py --threads $(THREADS) --loops $(LOOPS) \
		--seed $(SEED) --scales $(SCALES) --output "$(RESULTS)"

clean:
	rm -rf .build
