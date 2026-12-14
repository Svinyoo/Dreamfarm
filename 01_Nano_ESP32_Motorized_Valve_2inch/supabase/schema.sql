-- ตารางเก็บคำสั่งหมุนเปิด-ปิดวาล์วน้ำสำหรับระบบ DreamFarm IoT (Nano ESP32)
-- นำไปรันใน Supabase Dashboard -> SQL Editor

create table if not exists public.valve_commands (
  id bigint generated always as identity primary key,
  action text not null check (action in ('open', 'close')),
  requested_by text not null default 'unknown',
  created_at timestamptz not null default now(),
  claimed_at timestamptz,
  finished_at timestamptz,
  status text not null default 'pending'
    check (status in ('pending', 'applying', 'done', 'expired', 'failed', 'superseded'))
);

-- Index สำหรับดึงคำสั่งที่รออยู่และแสดงประวัติล่าสุด
create index if not exists idx_valve_commands_status_id
  on public.valve_commands (status, id desc);

-- เปิด Row Level Security (RLS)
-- ไม่สร้าง policy ให้ client เข้าตารางโดยตรง
-- การอ่าน/เขียนทั้งหมดจะผ่าน Edge Function ด้วย service role key ฝั่ง server เท่านั้น
alter table public.valve_commands enable row level security;
