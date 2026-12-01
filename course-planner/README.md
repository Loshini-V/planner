# Automatic Course Prerequisite Planner (C backend + database + web frontend)

## Fastest way to see it working (no install)
Double-click `public/index.html`. It runs entirely in the browser (data is saved in the browser).

## Full version: C backend + database file
You only need a C compiler (gcc). No other libraries.

    Linux / macOS / WSL :   make          then   ./planner
    Windows (MinGW gcc) :   gcc -O2 -o planner.exe backend/server.c -lws2_32     then   planner.exe

Open http://localhost:8080 and click **Load sample courses**.
If the port is busy: `./planner 9000` and open http://localhost:9000.
Options: `./planner [port] [database-file] [frontend-folder]` (run it from this project folder).

| Layer    | Technology                          | File                         |
|----------|-------------------------------------|------------------------------|
| Frontend | HTML, CSS, JavaScript, SVG graph    | `public/index.html`          |
| Backend  | C: HTTP server, REST API, algorithms| `backend/server.c`           |
| Database | text database file `planner.db` (tables: courses, prerequisites, plans) | created automatically |
| Optional | same backend using SQLite (`make sqlite`) | `backend/server_sqlite.c`, `database/schema.sql` |

## How the C code works
* **Graph**: each course is a vertex; each prerequisite is a directed edge (prerequisite -> course). A course may have several prerequisites.
* **Topological sort** (Kahn's algorithm, `make_plan`): repeatedly takes courses with no unfinished prerequisites. If some are never taken, there is a cycle.
* **Cycle check on edit** (`has_cycle`): a change that creates a loop is rolled back.
* **Semester allocation**: a course is eligible only if all its prerequisites are completed or in an earlier semester. Eligible courses are ordered by the longest chain depending on them and added while they fit the credit limit. Courses that can never fit are reported as blocked.

## REST API
| Method | Path                            | Body                                  |
|--------|---------------------------------|---------------------------------------|
| GET    | `/api/courses`                  |                                       |
| POST   | `/api/courses`                  | `{"code","title","credits","pre":[]}` |
| DELETE | `/api/courses/{code}`           |                                       |
| PUT    | `/api/courses/{code}/completed` | `{"completed":true}`                  |
| PUT    | `/api/courses/{code}/prereqs`   | `{"pre":["CS101"]}`                   |
| POST   | `/api/plan`                     | `{"limit":6}`                         |
| GET    | `/api/plans`                    | last 5 saved plans                    |
| POST   | `/api/sample`, `/api/clear`     | load sample data / remove everything  |

## Troubleshooting
* Page says "Running in the browser without the C server": you opened the file directly, or `./planner` is not running. Both work; only the C server saves to `planner.db`.
* `bind` / "Cannot use port": another program uses 8080; start with a different port.
* Blank page at http://localhost:8080: start `./planner` from the project folder (it looks for the `public` folder next to you), or pass the folder: `./planner 8080 planner.db path/to/public`.
