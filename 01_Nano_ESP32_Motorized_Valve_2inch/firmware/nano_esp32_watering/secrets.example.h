#pragma once

// คัดลอกไฟล์นี้เป็นชื่อ "secrets.h" ในโฟลเดอร์เดียวกัน แล้วกรอกค่าจริงก่อนอัปโหลดลงบอร์ด Nano ESP32
// ห้ามอัปโหลดไฟล์ secrets.h ขึ้น GitHub เด็ดขาด!

const char* WIFI_SSID = "YOUR_WIFI_2G_SSID";
const char* WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";
const char* SUPABASE_FUNCTION_URL = "https://YOUR_PROJECT_REF.supabase.co/functions/v1/water";
const char* DEVICE_SECRET = "ใส่ค่าสุ่มยาวอย่างน้อย32ตัว-ให้ตรงกับในSupabase";

// วาง Root CA PEM ของ certificate chain สำหรับ YOUR_PROJECT_REF.supabase.co
// ดูวิธีดึงค่า Root CA ได้ในไฟล์ คู่มือระบบรดน้ำ-Nano-ESP32.md
const char* ROOT_CA = R"CERT(
-----BEGIN CERTIFICATE-----
PASTE_ROOT_CA_PEM_HERE
-----END CERTIFICATE-----
)CERT";
