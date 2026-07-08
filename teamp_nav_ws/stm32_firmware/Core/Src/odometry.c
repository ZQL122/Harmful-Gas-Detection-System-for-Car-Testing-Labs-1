/**
 * @file    odometry.c
 * @brief   Differential drive odometry
 *
 * Uses standard differential drive kinematics:
 *   d_center = (d_left + d_right) / 2
 *   d_theta  = (d_right - d_left) / wheel_base
 *
 * Updates:
 *   x     += d_center * cos(theta)
 *   y     += d_center * sin(theta)
 *   theta += d_theta
 */
#include "odometry.h"
#include <math.h>

void Odometry_Init(Odometry_t *odo)
{
    odo->x_mm = 0.0f;
    odo->y_mm = 0.0f;
    odo->theta_rad = 0.0f;
    odo->vx_mms = 0.0f;
    odo->vtheta_rads = 0.0f;
}

void Odometry_Update(Odometry_t *odo, float delta_left, float delta_right,
                     float wheel_base, float dt)
{
    if (dt <= 0.0f) return;
    
    /* Distance traveled by center point */
    float d_center = (delta_left + delta_right) / 2.0f;
    
    /* Rotation (radians) */
    float d_theta = (delta_right - delta_left) / wheel_base;
    
    /* Update pose using midpoint method for better accuracy */
    float theta_mid = odo->theta_rad + d_theta / 2.0f;
    odo->x_mm += d_center * cosf(theta_mid);
    odo->y_mm += d_center * sinf(theta_mid);
    odo->theta_rad += d_theta;
    
    /* Normalize theta to [-PI, PI] */
    if (odo->theta_rad > (float)M_PI) odo->theta_rad -= 2.0f * (float)M_PI;
    if (odo->theta_rad < -(float)M_PI) odo->theta_rad += 2.0f * (float)M_PI;
    
    /* Velocities */
    odo->vx_mms = d_center / dt;
    odo->vtheta_rads = d_theta / dt;
}

void Odometry_Reset(Odometry_t *odo)
{
    Odometry_Init(odo);
}
