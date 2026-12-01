# Course Prerequisite Planner
#   make            builds ./planner  (C only, no extra libraries needed)
#   make sqlite     builds ./planner_sqlite  (optional version that stores data in SQLite; needs libsqlite3-dev)
CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -std=c99 -D_POSIX_C_SOURCE=200809L
ifeq ($(OS),Windows_NT)
  NETLIB := -lws2_32
  EXE    := .exe
endif

planner$(EXE): backend/server.c
	$(CC) $(CFLAGS) -o $@ backend/server.c $(NETLIB)

sqlite: backend/server_sqlite.c
	$(CC) $(CFLAGS) -o planner_sqlite$(EXE) backend/server_sqlite.c -lsqlite3 $(NETLIB)

run: planner$(EXE)
	./planner$(EXE)

clean:
	rm -f planner planner.exe planner_sqlite planner_sqlite.exe planner.db
