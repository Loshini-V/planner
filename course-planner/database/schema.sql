-- Course Prerequisite Planner : SQLite schema
-- (the same statements are embedded in backend/server.c and run automatically at start-up)
PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS courses (
    code       TEXT PRIMARY KEY,                       -- e.g. CS101
    title      TEXT NOT NULL,
    credits    INTEGER NOT NULL CHECK (credits BETWEEN 1 AND 10),
    completed  INTEGER NOT NULL DEFAULT 0 CHECK (completed IN (0,1)),
    created_at TEXT DEFAULT CURRENT_TIMESTAMP
);

-- One row per edge of the prerequisite graph:  requires_code  ->  course_code
CREATE TABLE IF NOT EXISTS prerequisites (
    course_code   TEXT NOT NULL REFERENCES courses(code) ON DELETE CASCADE,
    requires_code TEXT NOT NULL REFERENCES courses(code) ON DELETE CASCADE,
    PRIMARY KEY (course_code, requires_code),
    CHECK (course_code <> requires_code)
);

-- History of generated study plans
CREATE TABLE IF NOT EXISTS plans (
    id              INTEGER PRIMARY KEY AUTOINCREMENT,
    credit_limit    INTEGER NOT NULL,
    semesters       INTEGER NOT NULL,
    courses_planned INTEGER NOT NULL,
    created_at      TEXT DEFAULT CURRENT_TIMESTAMP
);
