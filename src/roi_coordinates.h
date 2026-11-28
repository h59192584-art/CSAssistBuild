#pragma once
#include <cmath>
// Continuous box edge coordinates, not discrete pixel indices.
inline float modelCoordinateToRoi(float raw,float coordinateScale,int modelSize,int extent) {
    if(modelSize<=0||extent<=0||!std::isfinite(raw))return raw;
    return raw*coordinateScale*static_cast<float>(extent)/static_cast<float>(modelSize);
}
