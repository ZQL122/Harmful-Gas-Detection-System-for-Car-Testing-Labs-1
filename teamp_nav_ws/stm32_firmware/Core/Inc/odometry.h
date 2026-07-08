/**
 * @file    odometry.h
 * @brief   Differential drive odometry calculation
 */
#ifndef __ODOMETRY_H
#define __ODOMETRY_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Odometry state */
typedef struct {
    float x_mm;            /* X position in mm */
    float y_mm;            /* Y position in mm */
    float theta_rad;       /* Orientation in radians */
    float vx_mms;          /* Linear velocity in mm/s */
    float vtheta_rads;     /* Angular velocity in rad/s */
} Odometry_t;

/**
 * Initialize odometry to zero.
 */
void Odometry_Init(Odometry_t *odo);

/**
 * Update odometry from left/right encoder deltas.
 * Call this at a fixed rate (e.g., 50Hz).
 * 
 * @param odo          Odometry state to update
 * @param delta_left   Left wheel travel distance in mm (since last call)
 * @param delta_right  Right wheel travel distance in mm
 * @param wheel_base   Distance between wheels in mm
 * @param dt           Time since last update in seconds
 */
void Odometry_Update(Odometry_t *odo, float delta_left, float delta_right,
                     float wheel_base, float dt);

/**
 * Reset odometry to zero.
 */
void Odometry_Reset(Odometry_t *odo);

#ifdef __cplusplus
}
#endif

#endif /* __ODOMETRY_H */
