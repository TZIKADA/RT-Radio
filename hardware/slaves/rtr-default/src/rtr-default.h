#ifndef RTR_DEFAULT_H
#define RTR_DEFAULT_H
#include <Arduino.h>

class DCMotor {
private:
    byte pin1;
    byte pin2;
    int speed;

public:
    DCMotor(byte, byte, int);
    void clockwise();
    void antiClockwise();
    void stop();
    void motorDelay();
};

#endif
