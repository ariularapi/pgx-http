EXTENSION = pgx
MODULE_big = pgx
OBJS = src/pgx.o
DATA = sql/pgx--0.1.0.sql

SHLIB_LINK += -lcurl

PG_CONFIG ?= pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)
