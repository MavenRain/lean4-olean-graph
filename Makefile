TCC ?= tcc
TCCFLAGS ?= -Wall -Werror

SRCS = src/arena.c src/intern.c src/graph.c src/olean.c src/json.c src/main.c
HDRS = src/common.h src/intern.h src/graph.h src/olean.h src/json.h

.PHONY: all test test-unity test-compiled clean

all: olean-graph

olean-graph: $(SRCS) $(HDRS)
	$(TCC) $(TCCFLAGS) -o $@ $(SRCS)

test: olean-graph test-unity test-compiled

test-unity:
	$(TCC) $(TCCFLAGS) -run tests/test_olean_graph.c

test-compiled:
	$(TCC) $(TCCFLAGS) -o test_olean_graph tests/test_olean_graph.c
	./test_olean_graph
	rm -f test_olean_graph

clean:
	rm -f olean-graph test_olean_graph
