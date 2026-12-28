#ifndef WII_SOCIAL_H
#define WII_SOCIAL_H
#include <stddef.h>
int social_url(const char*slug,int sub,char*out,size_t cap);
const char*social_label(const char*slug);
int social_refresh(const char*slug);
int social_favorite(const char*slug);
int social_favorites(char (*out)[48],int max);
void social_recent_add(const char *slug, const char *name);
int social_recents(char (*slugs)[48], char (*names)[64], int max);
void social_recents_clear(void);   /* interfaz nueva: lista de favoritos SD (Seguidos) */
int social_toggle_favorite(const char*slug);
void social_screen(const char*slug,int sub);
void social_poll_vote(const char*slug,const char*choice);
int social_home(char*out,size_t cap);
#ifdef SOCIAL_MOCK
extern int social_test_stage;
#endif
#endif
