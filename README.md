# ESP32 FreeRTOS IoT Security Lock System

A production-grade, multi-tasking IoT security lock engineered for the **ESP32** using **ESP-IDF** and **FreeRTOS**. The system features real-time matrix keypad scanning, hardware-accelerated **SHA-256 cryptographic passcode hashing**, non-volatile storage (**NVS Flash**), and automated **Twilio Cellular OTP dispatch over HTTPS** upon breach detection.

---

## 🎮 Live Interactive Simulation

Test and interact with this hardware lock live in your web browser:

[![Run on Wokwi](https://img.shields.io/badge/Wokwi-Run%20Simulation-blue?style=for-the-badge&logo=wokwi)](https://wokwi.com/projects/470721294126547969)

> **Simulation Quick Start:**
> 1. Press **Play (▶️)** to boot the ESP32 and initialize virtual Wi-Fi (`Wokwi-GUEST`).
> 2. Enter **3 wrong PIN attempts** to trigger the continuous alarm lockout state.
> 3. Enter **`##`** on the keypad to disarm/clear the active alarm.
> 4. Enter **`##*`** on the keypad to request a Twilio SMS OTP dispatch and enter **PIN Reset Mode**.

---

## 🏗️ System Architecture

The software is decoupled into independent, preemptive FreeRTOS threads communicating via thread-safe queues: