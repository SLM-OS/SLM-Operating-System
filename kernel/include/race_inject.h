/*
 * race_inject.h - debug-only delay injection at racing points
 * (scheduler-correctness gauntlet, epic #1365).
 *
 * A reproduction of a rare scheduler race can widen the racing window with a
 * delay at the racing point:
 *
 *     RACE_INJECT_POINT(RI_S2_STEAL_AFTER_POP);
 *
 * With RACE_INJECT=OFF (every production image, and test kernels unless the
 * option is given) the macro expands to nothing and race_inject.c is not
 * built, so the image is unchanged.
 *
 * With RACE_INJECT=ON (make kernel-test RACE_INJECT=ON) a test arms a point:
 *
 *     race_inject_arm(RI_S2_STEAL_AFTER_POP, 200, 1000, RACE_INJECT_ANY_CPU);
 *
 * and each of the next 1000 hits of that point spins 200 us on the hitting
 * CPU (interrupts left as the caller had them), counting hits and delays.
 *
 * Point ids are plain integers, one range per component so the branches do
 * not collide: S0 100-199, S1 200-299, S2 300-399, S3 400-499, S4 500-599,
 * S5 600-699, S6 700-799. Each component defines its own ids in its own code.
 */
#ifndef SLMOS_RACE_INJECT_H
#define SLMOS_RACE_INJECT_H

#include <stdint.h>

#define RACE_INJECT_MAX_POINTS   800u
#define RACE_INJECT_ANY_CPU      0xFFFFFFFFu

#if defined(CONFIG_RACE_INJECT)

/* Arm point `id`: the next `count` hits on `cpu` (or any CPU) spin `delay_us`. */
void race_inject_arm(uint32_t id, uint32_t delay_us, uint32_t count,
                     uint32_t cpu);
void race_inject_disarm(uint32_t id);
/* Hits seen and delays applied since the last arm (or boot). */
uint32_t race_inject_hits(uint32_t id);
uint32_t race_inject_delays(uint32_t id);
void race_inject_hit(uint32_t id);

#define RACE_INJECT_POINT(id) race_inject_hit((uint32_t)(id))

#else

#define RACE_INJECT_POINT(id) do { } while (0)

#endif /* CONFIG_RACE_INJECT */

#endif /* SLMOS_RACE_INJECT_H */
