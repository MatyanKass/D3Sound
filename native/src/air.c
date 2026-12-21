/*
 * Воздух: скорость звука (идеальный газ с водяным паром), плотность
 * и поглощение по ISO 9613-1. Порт src/audio/air.js.
 */
#include "acoustics.h"

#define GAS_R 8.314462618
#define M_DRY 0.0289647
#define M_H2O 0.018016
#define T_ZERO 273.15
#define P_REF 101.325

const double d3s_band_hz[D3S_BANDS] = {125, 250, 500, 1000, 2000, 4000, 8000};

static double vapor_fraction(double temp_c, double humidity, double kpa) {
  double T = temp_c + T_ZERO;
  double psat = P_REF * pow(10.0, -6.8346 * pow(273.16 / T, 1.261) + 4.6151);
  return d3s_clamp(d3s_clamp(humidity, 0, 100) / 100.0 * psat / D3S_MAX(1.0, kpa), 0, 0.9);
}

double d3s_sound_speed(double temp_c, double humidity, double kpa) {
  double xw = vapor_fraction(temp_c, humidity, kpa);
  double M = (1 - xw) * M_DRY + xw * M_H2O;
  double gamma = (1 - xw) * 1.4 + xw * 1.33;
  return sqrt(gamma * GAS_R * (temp_c + T_ZERO) / M);
}

double d3s_air_density(double temp_c, double humidity, double kpa) {
  double xw = vapor_fraction(temp_c, humidity, kpa);
  double M = (1 - xw) * M_DRY + xw * M_H2O;
  return kpa * 1000.0 * M / (GAS_R * (temp_c + T_ZERO));
}

double d3s_air_absorption(double f, double temp_c, double humidity, double kpa) {
  double T = temp_c + T_ZERO;
  double pa = kpa / P_REF;
  double Tr = T / 293.15;
  double h = 100 * vapor_fraction(temp_c, humidity, kpa);
  double frO = pa * (24 + 4.04e4 * h * (0.02 + h) / (0.391 + h));
  double frN = pa * pow(Tr, -0.5) * (9 + 280 * h * exp(-4.170 * (pow(Tr, -1.0 / 3.0) - 1)));
  double f2 = f * f;
  double classic = 1.84e-11 / pa * sqrt(Tr);
  double oxygen = 0.01275 * exp(-2239.1 / T) / (frO + f2 / frO);
  double nitrogen = 0.1068 * exp(-3352.0 / T) / (frN + f2 / frN);
  return 8.686 * f2 * (classic + pow(Tr, -2.5) * (oxygen + nitrogen));
}

void d3s_air_init(d3s_air *a, double temp_c, double humidity, double kpa) {
  int b;
  temp_c = d3s_clamp(temp_c, -100, 200);
  kpa = d3s_clamp(kpa, 1, 1000);
  a->c = d3s_sound_speed(temp_c, humidity, kpa);
  a->rho = d3s_air_density(temp_c, humidity, kpa);
  for (b = 0; b < D3S_BANDS; b++) a->alpha_db[b] = d3s_air_absorption(d3s_band_hz[b], temp_c, humidity, kpa);
}
