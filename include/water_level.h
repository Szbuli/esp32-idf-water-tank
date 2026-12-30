#pragma once

void water_level_init();
void water_level_update(int distance_mm);
void water_level_set_unknown();

void persistSensorHeight(int sensorHeight);
void persistMaxWaterLevel(int maxWaterLevel);
void persistTankFootprint(float tankFootprint);
