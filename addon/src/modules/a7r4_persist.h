#ifndef A7R4_PERSIST_H
#define A7R4_PERSIST_H

/* Full 5-page settings auto-persistence stored cleanly in /log/a7r4_cfg.bin
 * (500MB VFAT /log partition — isolated from /, /usr, /setting, and bootloaders). */
void a7r4_persist_mark_dirty(void);
void a7r4_persist_tick(void);
void a7r4_persist_clear(void);

/* Returns 1 if a valid saved config was loaded and applied, 0 otherwise. */
int  a7r4_persist_load_and_apply(int fallback_lut_enable);

#endif /* A7R4_PERSIST_H */
