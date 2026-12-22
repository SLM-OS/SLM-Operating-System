#define SPINLOCK_H
#include <stdint.h>
typedef struct {int x;} spinlock_t; typedef uint64_t irqflags_t; typedef uint64_t irq_flags_t; static inline void spin_init(spinlock_t*l){}
#define SPINLOCK_INIT {0}
#define SPINLOCK_INIT_NAMED(n) {0}
static inline void spin_lock_init(spinlock_t*l){}
static inline uint64_t spin_lock_irqsave(spinlock_t*l){return 0;}
static inline void spin_unlock_irqrestore(spinlock_t*l,uint64_t f){}
static inline void spin_lock(spinlock_t*l){} static inline void spin_unlock(spinlock_t*l){}
