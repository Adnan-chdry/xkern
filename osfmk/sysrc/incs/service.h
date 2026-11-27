#ifndef SYSRC_SERVICE_H
#define SYSRC_SERVICE_H

#include "types.h"
#include <kernel.config>

#define SVC_NAME_MAX  32
#define SVC_TEXT_MAX  96
#define SVC_EXEC_MAX  192
#define SVC_LIST_MAX  SYSRC_MAX_DEPS

enum svc_type {
    SVC_ONESHOT = 0, /* command returns immediately */
    SVC_APP     = 1, /* XC/XVM application bundle */
    SVC_FORK    = 2, /* spawn a separate task */
};

enum svc_state {
    SVC_OFFLINE = 0,
    SVC_ACTIVE,
    SVC_FAILED,
    SVC_SKIPPED,
};

struct sysrc_service {
    char name[SVC_NAME_MAX];
    char desc[SVC_TEXT_MAX];
    char exec[SVC_EXEC_MAX];
    char after[SVC_LIST_MAX][SVC_NAME_MAX];
    char wants[SVC_LIST_MAX][SVC_NAME_MAX];
    char requires[SVC_LIST_MAX][SVC_NAME_MAX];
    char target[SVC_NAME_MAX];
    char on_failure[SVC_NAME_MAX];
    char condition_hw[SVC_TEXT_MAX];
    char condition_arg[SVC_TEXT_MAX];
    char condition_file[SVC_TEXT_MAX];
    char condition_perm[SVC_TEXT_MAX];
    char perm[SVC_TEXT_MAX];
    u8   type;
    u8   state;
    u8   visit; /* 0 = unseen, 1 = in progress (cycle guard), 2 = done */
};

/* unit loading / graph */
int  service_load_all(void);
struct sysrc_service *service_find(const char *name);
int  service_count(void);
int  service_start(const char *name);
int  service_start_target(const char *target);
int  service_start_default(void);
void service_dump(void);

#endif /* SYSRC_SERVICE_H */
