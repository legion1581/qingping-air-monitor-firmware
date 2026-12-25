/* Direct /dev/i2c-* access to the CGS2 sensors, for kernels without the stock
 * Qingping sensor drivers (our 6.1 build). All functions return 0 on success. */
#ifndef SENSORS_I2C_H
#define SENSORS_I2C_H

int  si_open(void);                     /* opens buses, starts SCD40, enables PM */
void si_close(void);                    /* stops SCD40/SGP40 heater, PM off */
int  si_sht4x(float *t, float *rh);     /* SHT4x 0x44: °C, %RH (raw, uncompensated) */
int  si_scd40(int *co2, float *t, float *rh); /* -1 while no new sample (5 s cadence) */
int  si_sgp40_raw(float t, float rh, int *sraw); /* SGP40 0x59: raw VOC ticks */
int  si_opt3004(float *lux);            /* OPT3004 0x45 */
int  si_pm(int *pm1, int *pm25, int *pm10, char sn[9]); /* PM module i2c3 0x12 */
/* SCD40 calibration (both stop and restart periodic measurement, ~1.5 s).
 * ASC is set in RAM only (no EEPROM write): apply it after every si_open().
 * FRC: the sensor must have run >= 3 min in the reference air; *corr = ppm. */
int  si_scd40_asc(int on);
int  si_scd40_frc(int ppm, int *corr);

#endif
