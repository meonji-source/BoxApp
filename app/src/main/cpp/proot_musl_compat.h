/* Force-included into C files when CI builds Termux proot against musl (it targets bionic). */
#ifndef __ASSEMBLER__
#include <errno.h>
#include <sys/resource.h>
#include <sys/statfs.h>
#include <unistd.h>

#ifndef MSG_COPY
#define MSG_COPY 040000
#endif
#ifndef TEMP_FAILURE_RETRY
#define TEMP_FAILURE_RETRY(exp) ({ long rc_; do rc_ = (long)(exp); while (rc_ == -1 && errno == EINTR); rc_; })
#endif
#endif
