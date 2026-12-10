/*
 * bg_engine.h - the rules and the computer players of the four board games
 * (dammen, schaken, vier op een rij, reversi).
 *
 * A C port of schaak.js, dammen.js, vieropeenrij.js and reversi.js from the
 * Bordspellen QML app (1.7.1). The rules must stay exactly the same as there:
 * a game is exchanged as a move list with the QML app, the web page and the
 * relay server, and every side replays that list with its own engine, so a
 * move one side accepts must be accepted by all.
 *
 * Moves on the wire:
 *   schaak        from | to << 6 | promotion << 12
 *   dammen        from | to << 7   (every hop of a multiple capture is a move)
 *   vieropeenrij  the column, 0..6
 *   reversi       the square, 0..63, or 64 for a pass
 *
 * All functions are reentrant: the computer player runs in its own thread.
 */
#ifndef BG_ENGINE_H
#define BG_ENGINE_H

#include <stdint.h>

enum { BG_DAMMEN = 0, BG_SCHAAK = 1, BG_VIER = 2, BG_REVERSI = 3, BG_NGAMES = 4 };

/* colours: FIRST moves first (white, red, black in reversi) */
#define BG_FIRST       1
#define BG_SECOND      2

/* game states */
#define BG_RUNNING     0
#define BG_FIRST_WON   1
#define BG_SECOND_WON  2
#define BG_DRAW        3

#define BG_LEVEL_EASY   1
#define BG_LEVEL_NORMAL 2
#define BG_LEVEL_HARD   3

#define BG_MAX_MOVES   600      /* the longest list any game accepts (schaak) */
#define BG_PASS        64       /* reversi: no move possible */

/* chess piece codes on bg_pos_t.board: + white, - black */
#define BG_PAWN   1
#define BG_KNIGHT 2
#define BG_BISHOP 3
#define BG_ROOK   4
#define BG_QUEEN  5
#define BG_KING   6

/* The position after a move list, as the screens need it. */
typedef struct {
    int  valid;
    int  cells;                 /* 100 dammen, 64 schaak/reversi, 42 vier op een rij */
    int  board[100];            /* schaak: square 0 = a1; dammen: 0 = bottom left; vier: row 0 = top; reversi: row 0 = top */
    int  to_move;               /* BG_FIRST / BG_SECOND */
    int  state;                 /* BG_RUNNING ... BG_DRAW */
    char result[48];            /* "Schaakmat", "Remise" ... when the game is over */
    int  last_from, last_to;
    char last_text[24];         /* "e2-e4", "c3xe5", "d3", "Zwart past" */
    int  last_cell;             /* vier op een rij: the disc dropped last */
    int  win_cells[8];
    int  n_win;
    int  in_check;
    int  continuation;          /* dammen: the piece that must go on capturing, else -1 */
} bg_pos_t;

const char * bg_game_key(int g);            /* "dammen", "schaak", "vieropeenrij", "reversi" */
const char * bg_game_title(int g);          /* "Dammen", "Schaken", ... */
int          bg_game_from_key(const char * key);   /* -1 when unknown */
int          bg_max_moves(int g);
int          bg_max_move(int g);
const char * bg_level_name(int g, int level);

/* Replays the list from the start. 0 (and out->valid 0) when a move is not legal. */
int bg_replay(int g, const int * moves, int n, bg_pos_t * out);

/* schaak / dammen: the squares the piece on 'from' may go to after the list. */
int bg_targets_from(int g, const int * moves, int n, int from, int * out);

/* The wire move from -> to (schaak: promoting to 'promo' when it is a
 * promotion), or -1 when it is not legal after the list. */
int bg_find_move(int g, const int * moves, int n, int from, int to, int promo);

/* The computer's move (wire form) after the list for the given level, or -1
 * when there is none. Can take seconds (schaak, moeilijk): call it from a
 * worker thread. 'seed' makes the random choices. */
int bg_choose_move(int g, const int * moves, int n, int level, uint32_t seed);

/* reversi: the squares 'colour' (BG_FIRST black / BG_SECOND white) may play. */
int bg_reversi_moves(const int * board, int colour, int * out);

/* vier op een rij: the row a disc dropped in 'col' lands on, -1 when full. */
int bg_vier_drop_row(const int * board, int col);

/* The from / to square of a wire move (schaak, dammen). */
int bg_move_from(int g, int m);
int bg_move_to(int g, int m);

/* Chess perft (tests): leaf nodes 'depth' plies after the position 'fen'. */
uint64_t bg_chess_perft(const char * fen, int depth);

#endif
