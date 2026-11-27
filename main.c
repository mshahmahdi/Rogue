#include <ctype.h>
#include <errno.h>
#include <ncurses.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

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

static void player_screen(const char *name)
{
    char title[NAME_MAX_LEN + 10];
    snprintf(title, sizeof title, "Welcome, %s", name);
    notice(title, "Dungeon gameplay is not implemented yet.");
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
        const bool visible = draw_screen("ROGUE / TERMINAL PROTOTYPE");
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
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    run_menu();
    endwin();
    return 0;
}
