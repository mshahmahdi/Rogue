#include <ctype.h>
#include <errno.h>
#include <ncurses.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define ACCOUNT_FILE "accounts.tsv"
#define NAME_MAX_LEN 24
#define PASSWORD_MAX_LEN 64
#define EMAIL_MAX_LEN 80
#define MIN_ROWS 12
#define MIN_COLS 48

/* A record stays on one line so its fields cannot drift across files. */
typedef struct {
    char name[NAME_MAX_LEN + 1];
    char email[EMAIL_MAX_LEN + 1];
    char hash[crypto_pwhash_STRBYTES];
} Account;

typedef enum { STORE_ERROR, NOT_FOUND, FOUND } Lookup;

static bool valid_name(const char *name)
{
    if (*name == '\0') return false;
    for (; *name; ++name) {
        if (!isalnum((unsigned char)*name) && *name != '_' && *name != '-') {
            return false;
        }
    }
    return true;
}

/* This is a basic classroom check, not full email syntax validation. */
static bool valid_email(const char *email)
{
    const char *at = strchr(email, '@');
    const char *dot = strrchr(email, '.');
    return at && at > email && dot && dot > at + 1 && dot[1] &&
           !strchr(at + 1, '@') && !strchr(email, ' ');
}

static bool valid_password(const char *password)
{
    bool upper = false, lower = false, digit = false;
    if (strlen(password) < 7) return false;
    for (; *password; ++password) {
        const unsigned char ch = (unsigned char)*password;
        upper |= isupper(ch) != 0;
        lower |= islower(ch) != 0;
        digit |= isdigit(ch) != 0;
    }
    return upper && lower && digit;
}

static Lookup find_account(const char *name, Account *account)
{
    FILE *file = fopen(ACCOUNT_FILE, "r");
    if (!file) return errno == ENOENT ? NOT_FOUND : STORE_ERROR;

    char line[sizeof(Account) + 4];
    Lookup result = NOT_FOUND;

    while (fgets(line, sizeof line, file)) {
        char *end = strchr(line, '\n');
        char *email = strchr(line, '\t');
        char *hash = email ? strchr(email + 1, '\t') : NULL;
        /* Reject incomplete records instead of silently accepting corruption. */
        if (!end || !email || !hash || strchr(hash + 1, '\t')) {
            result = STORE_ERROR;
            break;
        }
        *end = '\0';
        *email++ = '\0';
        *hash++ = '\0';
        if (strlen(line) > NAME_MAX_LEN || !valid_name(line) ||
            strlen(email) > EMAIL_MAX_LEN || !valid_email(email) ||
            !*hash || strlen(hash) >= sizeof account->hash) {
            result = STORE_ERROR;
            break;
        }
        if (strcmp(line, name) == 0) {
            if (account) {
                strcpy(account->name, line);
                strcpy(account->email, email);
                strcpy(account->hash, hash);
            }
            result = FOUND;
            break;
        }
    }

    if (ferror(file)) result = STORE_ERROR;
    if (fclose(file) == EOF) result = STORE_ERROR;
    return result;
}

static bool save_account(const Account *account)
{
    FILE *file = fopen(ACCOUNT_FILE, "a");
    if (!file) return false;
    const bool written = fprintf(file, "%s\t%s\t%s\n", account->name,
                                 account->email, account->hash) >= 0;
    /* Buffered writes can fail on close even if fprintf succeeded. */
    return fclose(file) == 0 && written;
}

static bool draw_screen(const char *title)
{
    erase();
    if (LINES < MIN_ROWS || COLS < MIN_COLS) {
        mvaddnstr(0, 0, "Resize to 48 x 12 (Esc: back/quit)", COLS - 1);
        refresh();
        return false;
    }
    box(stdscr, 0, 0);
    attron(A_BOLD);
    mvaddstr(1, 2, title);
    attroff(A_BOLD);
    return true;
}

static bool is_enter(int key)
{
    return key == '\n' || key == '\r' || key == KEY_ENTER;
}

/* Render only the visible tail, but keep the complete bounded input. */
static bool prompt(const char *title, const char *label, const char *hint,
                   char *out, size_t capacity, bool secret)
{
    size_t len = 0;
    out[0] = '\0';
    for (;;) {
        const bool visible = draw_screen(title);
        if (visible) {
            mvaddnstr(3, 2, label, COLS - 4);
            mvaddnstr(6, 2, hint, COLS - 4);
            mvaddstr(8, 2, "Enter: confirm | Esc: cancel");
            const size_t width = (size_t)(COLS - 5);
            const size_t start = len > width ? len - width : 0;
            move(4, 2);
            for (size_t i = start; i < len; ++i) {
                addch(secret ? '*' : (unsigned char)out[i]);
            }
        }
        curs_set(visible ? 1 : 0);
        refresh();
        const int key = getch();
        if (key == 27 || key == ERR || (visible && is_enter(key))) {
            curs_set(0);
            return visible && is_enter(key);
        }
        if (!visible) continue;
        if (key == KEY_BACKSPACE || key == 127 || key == '\b') {
            if (len) out[--len] = '\0';
        } else if (key >= 32 && key <= 126) {
            if (len + 1 < capacity) {
                out[len++] = (char)key;
                out[len] = '\0';
            } else {
                beep();
            }
        }
    }
}

static void notice(const char *title, const char *message)
{
    for (;;) {
        if (draw_screen(title)) {
            mvaddnstr(4, 2, message, COLS - 4);
            mvaddstr(8, 2, "Press Enter or Esc to return.");
        }
        refresh();
        const int key = getch();
        if (key == ERR || key == 27 || is_enter(key)) return;
    }
}

static void register_account(void)
{
    static const char title[] = "Create account";
    Account account = {0};
    char password[PASSWORD_MAX_LEN + 1];
    for (;;) {
        if (!prompt(title, "Username", "1-24 letters, digits, _ or -",
                    account.name, sizeof account.name, false)) return;
        if (!valid_name(account.name)) {
            notice(title, "Invalid username.");
            continue;
        }
        Lookup status = find_account(account.name, NULL);
        if (status == NOT_FOUND) break;
        if (status == STORE_ERROR) {
            notice(title, "Cannot read the local account file.");
            return;
        }
        notice(title, "That username is already taken.");
    }
    do {
        if (!prompt(title, "Email", "Example: player@example.org",
                    account.email, sizeof account.email, false)) return;
        if (valid_email(account.email)) break;
        notice(title, "Enter an email like player@example.org.");
    } while (true);

    for (;;) {
        if (!prompt(title, "Password", "7-64 chars; use upper, lower and a digit",
                    password, sizeof password, true)) {
            sodium_memzero(password, sizeof password);
            return;
        }
        if (valid_password(password)) break;
        sodium_memzero(password, sizeof password);
        notice(title, "Password does not meet the requirements.");
    }

    const int hashed = crypto_pwhash_str(account.hash, password, strlen(password),
                                         crypto_pwhash_OPSLIMIT_INTERACTIVE,
                                         crypto_pwhash_MEMLIMIT_INTERACTIVE);
    sodium_memzero(password, sizeof password);
    if (hashed != 0) {
        notice(title, "Could not hash the password.");
    } else if (!save_account(&account)) {
        notice(title, "Cannot save the local account file.");
    } else {
        notice(title, "Account created. Choose Log in to continue.");
    }
}

enum {
    MAP_W = 44, MAP_H = 14, ROOM_COUNT = 6, MAX_MONSTERS = 8,
    LAST_FLOOR = 5, MAX_HP = 20, GAME_ROWS = MAP_H + 5, GAME_COLS = 48
};

typedef struct { int x, y; } Point;
typedef struct { Point pos; int hp; } Monster;
typedef struct {
    char map[MAP_H][MAP_W];
    bool seen[MAP_H][MAP_W];
    Monster monsters[MAX_MONSTERS];
    Point player;
    int floor, hp, gold, potions;
} Dungeon;

static bool same_point(Point a, Point b)
{
    return a.x == b.x && a.y == b.y;
}

static int distance(Point a, Point b)
{
    return abs(a.x - b.x) + abs(a.y - b.y);
}

static int direction(int delta)
{
    return (delta > 0) - (delta < 0);
}

static bool walkable(const Dungeon *d, Point p)
{
    return p.x > 0 && p.x < MAP_W - 1 && p.y > 0 && p.y < MAP_H - 1 &&
           d->map[p.y][p.x] != '#';
}

static Monster *monster_at(Dungeon *d, Point p)
{
    for (int i = 0; i < MAX_MONSTERS; ++i) {
        Monster *m = &d->monsters[i];
        if (m->hp > 0 && same_point(m->pos, p)) return m;
    }
    return NULL;
}

/* Trace sight through the map, allowing the blocking wall itself to be seen. */
static bool can_see(const Dungeon *d, Point a, Point b)
{
    const int dx = abs(b.x - a.x), dy = abs(b.y - a.y);
    const int sx = direction(b.x - a.x), sy = direction(b.y - a.y);
    int error = dx - dy;
    while (!same_point(a, b)) {
        const int twice = 2 * error;
        if (twice > -dy) { error -= dy; a.x += sx; }
        if (twice < dx) { error += dx; a.y += sy; }
        if (same_point(a, b)) return true;
        if (!walkable(d, a)) return false;
    }
    return true;
}

/* A chain of L-shaped corridors guarantees a path between all room centers. */
static void connect_rooms(Dungeon *d, Point a, Point b)
{
    while (a.x != b.x) {
        d->map[a.y][a.x] = '.';
        a.x += direction(b.x - a.x);
    }
    while (a.y != b.y) {
        d->map[a.y][a.x] = '.';
        a.y += direction(b.y - a.y);
    }
}

/* Sample eligible floor tiles in one pass, without a retry loop. */
static bool free_tile(Dungeon *d, Point *chosen)
{
    int count = 0;
    for (int y = 1; y < MAP_H - 1; ++y) {
        for (int x = 1; x < MAP_W - 1; ++x) {
            Point p = {x, y};
            if (d->map[y][x] != '.' || distance(p, d->player) < 4 ||
                monster_at(d, p)) continue;
            if (rand() % ++count == 0) *chosen = p;
        }
    }
    return count > 0;
}

static void generate_floor(Dungeon *d)
{
    Point centers[ROOM_COUNT];
    memset(d->map, '#', sizeof d->map);
    memset(d->seen, 0, sizeof d->seen);
    memset(d->monsters, 0, sizeof d->monsters);

    for (int i = 0; i < ROOM_COUNT; ++i) {
        /* Snake through a 3-by-2 grid so each corridor links neighbors. */
        const int row = i / 3, col = row ? 5 - i : i;
        const int x = 1 + col * 14 + rand() % 3;
        const int y = 1 + row * 6 + rand() % 2;
        const int w = 7 + rand() % 5, h = 3 + rand() % 2;
        centers[i] = (Point){x + w / 2, y + h / 2};
        for (int j = y; j < y + h; ++j) {
            memset(&d->map[j][x], '.', (size_t)w);
        }
        if (i) connect_rooms(d, centers[i - 1], centers[i]);
    }
    d->player = centers[0];
    const Point stairs = centers[ROOM_COUNT - 1];
    d->map[stairs.y][stairs.x] = '>';

    for (int i = 0; i < 7; ++i) {
        Point p;
        if (free_tile(d, &p)) d->map[p.y][p.x] = i < 2 ? '!' : '$';
    }
    for (int i = 0; i < MAX_MONSTERS && i < d->floor + 3; ++i) {
        Point p;
        if (free_tile(d, &p)) d->monsters[i] = (Monster){p, 3 + d->floor};
    }
}

static void draw_dungeon(Dungeon *d, const char *message)
{
    for (int y = 0; y < MAP_H; ++y) {
        for (int x = 0; x < MAP_W; ++x) {
            const Point p = {x, y};
            const bool visible = distance(d->player, p) <= 8 &&
                                 can_see(d, d->player, p);
            if (visible) d->seen[y][x] = true;
            chtype tile = ' ';
            if (visible) {
                tile = (unsigned char)d->map[y][x];
                if (monster_at(d, p)) tile = 'g' | A_BOLD;
                if (same_point(d->player, p)) tile = '@' | A_BOLD;
            } else if (d->seen[y][x]) {
                tile = (d->map[y][x] == '#' ? '#' : '.') | A_DIM;
            }
            mvaddch(y, x + 1, tile);
        }
    }
    mvprintw(MAP_H, 1, "Floor %d/%d  HP %d/%d  Gold %d  Potions %d",
             d->floor, LAST_FLOOR, d->hp, MAX_HP, d->gold, d->potions);
    mvaddnstr(MAP_H + 1, 1, message, COLS - 2);
    mvaddstr(MAP_H + 2, 1, "Arrows/hjkl: move   p: heal   >: stairs");
    mvaddstr(MAP_H + 3, 1, ".: wait   Esc: quit run");
}

static bool enemy_step(Dungeon *d, Monster *m, Point p)
{
    if (!walkable(d, p) || same_point(p, d->player) || monster_at(d, p)) return false;
    m->pos = p;
    return true;
}

/* Enemies take one action after a successful player action, not after redraws. */
static int enemy_turn(Dungeon *d)
{
    int damage = 0;
    for (int i = 0; i < MAX_MONSTERS && d->hp > 0; ++i) {
        Monster *m = &d->monsters[i];
        if (m->hp <= 0) continue;
        const int range = distance(m->pos, d->player);
        if (range == 1) {
            const int hit = 1 + (d->floor - 1) / 2;
            damage += hit;
            d->hp -= hit;
        } else if (range <= 6 && can_see(d, m->pos, d->player)) {
            const Point x_step = {m->pos.x + direction(d->player.x - m->pos.x), m->pos.y};
            const Point y_step = {m->pos.x, m->pos.y + direction(d->player.y - m->pos.y)};
            if (!enemy_step(d, m, x_step)) enemy_step(d, m, y_step);
        }
    }
    return damage;
}

static const char *move_player(Dungeon *d, Point next)
{
    Monster *m = monster_at(d, next);
    if (m) {
        m->hp -= 2 + rand() % 3;
        return m->hp <= 0 ? "Goblin defeated." : "You hit the goblin.";
    }
    d->player = next;
    char *tile = &d->map[next.y][next.x];
    if (*tile == '!') {
        ++d->potions;
        *tile = '.';
        return "You pick up a potion.";
    }
    if (*tile == '$') {
        d->gold += 5;
        *tile = '.';
        return "You pick up 5 gold.";
    }
    return *tile == '>' ? "Press > to use the stairs." : "";
}

static void player_screen(const char *name)
{
    Dungeon d = {.floor = 1, .hp = MAX_HP, .potions = 1};
    char message[96];
    bool won = false;
    generate_floor(&d);
    snprintf(message, sizeof message, "%s, find the stairs.", name);

    while (d.hp > 0 && !won) {
        erase();
        const bool fits = LINES >= GAME_ROWS && COLS >= GAME_COLS;
        if (fits) draw_dungeon(&d, message);
        else mvaddnstr(0, 0, "Resize to 48 x 19 (Esc: quit run)", COLS - 1);
        refresh();
        const int key = getch();
        if (key == 27 || key == ERR) return;
        if (!fits) continue;

        Point next = d.player;
        const char *event = "";
        switch (key) {
            case KEY_UP:    case 'k': --next.y; break;
            case KEY_DOWN:  case 'j': ++next.y; break;
            case KEY_LEFT:  case 'h': --next.x; break;
            case KEY_RIGHT: case 'l': ++next.x; break;
            case '.': event = "You wait."; break;
            case 'p':
                if (!d.potions || d.hp == MAX_HP) {
                    snprintf(message, sizeof message, "%s",
                             d.potions ? "Already at full health." : "No potions left.");
                    continue;
                }
                --d.potions;
                d.hp += 8;
                if (d.hp > MAX_HP) d.hp = MAX_HP;
                event = "You drink a potion.";
                break;
            case '>':
                if (d.map[d.player.y][d.player.x] != '>') {
                    snprintf(message, sizeof message, "Stand on the stairs first.");
                } else if (d.floor == LAST_FLOOR) {
                    won = true;
                } else {
                    ++d.floor;
                    generate_floor(&d);
                    snprintf(message, sizeof message, "You descend to floor %d.", d.floor);
                }
                continue;
            default: continue;
        }
        if (!same_point(next, d.player)) {
            if (!walkable(&d, next)) {
                snprintf(message, sizeof message, "A wall blocks the way.");
                continue;
            }
            event = move_player(&d, next);
        }
        const int damage = enemy_turn(&d);
        if (damage) {
            snprintf(message, sizeof message, "%s%sYou take %d damage.", event,
                     *event ? " " : "", damage);
        } else {
            snprintf(message, sizeof message, "%s", event);
        }
    }
    snprintf(message, sizeof message, "Floor %d/%d | Gold collected: %d",
             d.floor, LAST_FLOOR, d.gold);
    notice(won ? "You escaped the dungeon!" : "You fell in the dungeon.", message);
}

static void login(void)
{
    static const char title[] = "Log in";
    char name[NAME_MAX_LEN + 1];
    char password[PASSWORD_MAX_LEN + 1];
    Account account;

    if (!prompt(title, "Username", "Enter your local username.", name,
                sizeof name, false)) return;
    if (!prompt(title, "Password", "Enter your local password.", password,
                sizeof password, true)) {
        sodium_memzero(password, sizeof password);
        return;
    }
    const Lookup status = find_account(name, &account);
    const bool verified = status == FOUND &&
        crypto_pwhash_str_verify(account.hash, password, strlen(password)) == 0;
    sodium_memzero(password, sizeof password);
    if (status == STORE_ERROR) notice(title, "Cannot read the local account file.");
    else if (verified) player_screen(account.name);
    else notice(title, "Incorrect username or password.");
}

static void run_menu(void)
{
    enum { REGISTER, LOGIN, GUEST, QUIT, MENU_COUNT };
    static const char *const options[MENU_COUNT] = {
        "Create account", "Log in", "Continue as guest", "Quit"
    };
    int selected = REGISTER;
    for (;;) {
        const bool visible = draw_screen("ROGUE / DUNGEON CRAWLER");
        if (visible) {
            for (int i = 0; i < MENU_COUNT; ++i) {
                if (i == selected) attron(A_REVERSE);
                mvaddstr(3 + i, 4, options[i]);
                if (i == selected) attroff(A_REVERSE);
            }
            mvaddstr(9, 2, "Up/Down: move | Enter: select | Esc: quit");
        }
        refresh();
        const int key = getch();
        if (key == 27 || key == ERR) return;
        if (!visible) continue;
        if (key == KEY_UP) selected = (selected + MENU_COUNT - 1) % MENU_COUNT;
        else if (key == KEY_DOWN) selected = (selected + 1) % MENU_COUNT;
        else if (is_enter(key)) {
            switch (selected) {
                case REGISTER: register_account(); break;
                case LOGIN: login(); break;
                case GUEST: player_screen("Guest"); break;
                case QUIT: return;
            }
        }
    }
}

int main(void)
{
    if (sodium_init() < 0) {
        fputs("Failed to initialize libsodium.\n", stderr);
        return 1;
    }
    /* Newly created account files are readable only by their owner. */
    umask(S_IRWXG | S_IRWXO);
    srand((unsigned)time(NULL));
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    run_menu();
    endwin();
    return 0;
}
