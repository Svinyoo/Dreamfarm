import { createClient } from "npm:@supabase/supabase-js@2";

const cors = {
  "Access-Control-Allow-Origin": "*",
  "Access-Control-Allow-Headers":
    "authorization, x-client-info, apikey, content-type, x-device-secret, x-bypass-auth",
  "Access-Control-Allow-Methods": "GET, POST, PATCH, OPTIONS",
  "Content-Type": "application/json",
};

const reply = (body: unknown, status = 200) =>
  new Response(JSON.stringify(body), { status, headers: cors });

async function verifyAllowedUser(
  db: ReturnType<typeof createClient>,
  req: Request,
) {
  // 1) ตรวจสิทธิ์ Bypass (ค่าเริ่มต้น admin / 1234 — ปิดได้โดยตั้ง secret ENABLE_BYPASS=false)
  const bypassEnabled = (Deno.env.get("ENABLE_BYPASS") || "true").toLowerCase() !== "false";
  const bypassHeader = req.headers.get("x-bypass-auth") || "";
  if (bypassEnabled && bypassHeader) {
    const expectedUser = Deno.env.get("BYPASS_USER") || "admin";
    const expectedPass = Deno.env.get("BYPASS_PASS") || "1234";
    if (bypassHeader === `${expectedUser}:${expectedPass}`) {
      return { ok: true as const, actor: `${expectedUser} (bypass)` };
    }
    return { ok: false as const, status: 401, error: "ชื่อผู้ใช้หรือรหัสผ่านไม่ถูกต้อง" };
  }

  // 2) ตรวจสิทธิ์ Supabase Auth ปกติ
  const token = (req.headers.get("Authorization") || "").replace(
    /^Bearer\s+/i,
    "",
  );
  if (!token) return { ok: false as const, status: 401, error: "ต้องเข้าสู่ระบบ" };

  const {
    data: { user },
    error,
  } = await db.auth.getUser(token);
  const allowed = (Deno.env.get("ALLOWED_EMAIL") || "").toLowerCase();
  if (error || !user || !allowed || user.email?.toLowerCase() !== allowed) {
    return { ok: false as const, status: 403, error: "บัญชีนี้ไม่มีสิทธิ์ควบคุมวาล์ว" };
  }
  return { ok: true as const, actor: user.email || "user" };
}

Deno.serve(async (req) => {
  if (req.method === "OPTIONS") return new Response("ok", { headers: cors });

  const url = Deno.env.get("SUPABASE_URL")!;
  const key = Deno.env.get("SUPABASE_SERVICE_ROLE_KEY")!;
  const deviceSecret = Deno.env.get("DEVICE_SECRET") || "";
  const db = createClient(url, key);

  // 1) POST: ผู้ใช้จากหน้าเว็บกด "เปิดวาล์ว" หรือ "ปิดวาล์ว"
  if (req.method === "POST") {
    const auth = await verifyAllowedUser(db, req);
    if (!auth.ok) return reply({ error: auth.error }, auth.status);

    let body: Record<string, unknown>;
    try {
      body = await req.json();
    } catch {
      return reply({ error: "รูปแบบ JSON ไม่ถูกต้อง" }, 400);
    }

    const action = body.action;
    if (action !== "open" && action !== "close") {
      return reply({ error: "action ต้องเป็น 'open' หรือ 'close' เท่านั้น" }, 400);
    }

    // ยกเลิกคำสั่ง pending เก่าที่บอร์ดยังไม่ทันรับ เพื่อยึดคำสั่งล่าสุดของผู้ใช้เสมอ
    await db
      .from("valve_commands")
      .update({ status: "superseded", finished_at: new Date().toISOString() })
      .eq("status", "pending");

    const { data, error: insertError } = await db
      .from("valve_commands")
      .insert({ action, requested_by: auth.actor })
      .select("id, action")
      .single();

    if (insertError) return reply({ error: "บันทึกคำสั่งไม่สำเร็จ" }, 500);
    return reply({ ok: true, id: data.id, action: data.action });
  }

  // 2) GET: แยกตามสิทธิ์ — บอร์ด (x-device-secret) ดึงคำสั่ง, หน้าเว็บ (JWT/Bypass) ดูสถานะและประวัติ
  if (req.method === "GET") {
    const incomingSecret = req.headers.get("x-device-secret") || "";

    // 2a) หน้าเว็บขอดูสถานะวาล์วปัจจุบันและประวัติล่าสุด 5 รายการ
    if (!incomingSecret && (req.headers.get("Authorization") || req.headers.get("x-bypass-auth"))) {
      const auth = await verifyAllowedUser(db, req);
      if (!auth.ok) return reply({ error: auth.error }, auth.status);

      const { data: recent, error } = await db
        .from("valve_commands")
        .select("id, action, status, requested_by, created_at, finished_at")
        .order("id", { ascending: false })
        .limit(5);

      if (error) return reply({ error: "ดึงประวัติคำสั่งไม่สำเร็จ" }, 500);

      const { data: lastDone } = await db
        .from("valve_commands")
        .select("action")
        .eq("status", "done")
        .order("id", { ascending: false })
        .limit(1)
        .maybeSingle();

      return reply({
        current_state: lastDone?.action || "unknown",
        commands: recent || [],
      });
    }

    // 2b) บอร์ด Nano ESP32 มาดึงคำสั่งเปิด-ปิดวาล์ว
    if (!deviceSecret || incomingSecret !== deviceSecret) {
      return reply({ error: "อุปกรณ์ไม่ได้รับอนุญาต" }, 401);
    }

    // ปิดคำสั่ง pending ที่ค้างเกิน 2 นาที (expired)
    await db
      .from("valve_commands")
      .update({ status: "expired", finished_at: new Date().toISOString() })
      .eq("status", "pending")
      .lt("created_at", new Date(Date.now() - 120000).toISOString());

    // ปิดคำสั่ง applying ที่ค้างเกิน 2 นาที (failed)
    await db
      .from("valve_commands")
      .update({ status: "failed", finished_at: new Date().toISOString() })
      .eq("status", "applying")
      .lt("claimed_at", new Date(Date.now() - 120000).toISOString());

    // ดึงคำสั่งล่าสุดที่ยังรออยู่
    const { data: row, error } = await db
      .from("valve_commands")
      .select("id, action")
      .eq("status", "pending")
      .order("id", { ascending: false })
      .limit(1)
      .maybeSingle();

    if (error) return reply({ error: "อ่านคิวไม่สำเร็จ" }, 500);
    if (!row) return reply({ command: null });

    const { data: claimed, error: claimError } = await db
      .from("valve_commands")
      .update({ status: "applying", claimed_at: new Date().toISOString() })
      .eq("id", row.id)
      .eq("status", "pending")
      .select("id")
      .maybeSingle();

    if (claimError || !claimed) return reply({ command: null });
    return reply({ command: { id: row.id, action: row.action } });
  }

  // 3) PATCH: บอร์ดรายงานผลหลังสั่งหมุนวาล์วเสร็จ (done / failed) หรือแจ้งปิดอัตโนมัติ (auto_close)
  if (req.method === "PATCH") {
    const incomingSecret = req.headers.get("x-device-secret") || "";
    if (!deviceSecret || incomingSecret !== deviceSecret) {
      return reply({ error: "อุปกรณ์ไม่ได้รับอนุญาต" }, 401);
    }

    let b: Record<string, unknown>;
    try {
      b = await req.json();
    } catch {
      return reply({ error: "รูปแบบ JSON ไม่ถูกต้อง" }, 400);
    }

    // กรณีบอร์ดปิดวาล์วเองเพื่อความปลอดภัย (เช่น ครบเวลา safety cap หรือ Wi-Fi หลุดแล้วกลับมา)
    if (b.auto_close === true) {
      const now = new Date().toISOString();
      await db.from("valve_commands").insert({
        action: "close",
        requested_by: "device (auto-safety)",
        status: "done",
        claimed_at: now,
        finished_at: now,
      });
      return reply({ ok: true });
    }

    const id = Number(b.id);
    if (!Number.isInteger(id) || id < 1) {
      return reply({ error: "id ไม่ถูกต้อง" }, 400);
    }

    const status = b.status === "done" ? "done" : "failed";
    const { error } = await db
      .from("valve_commands")
      .update({ status, finished_at: new Date().toISOString() })
      .eq("id", id)
      .eq("status", "applying");

    if (error) return reply({ error: "อัปเดตสถานะไม่สำเร็จ" }, 500);
    return reply({ ok: true });
  }

  return reply({ error: "Method not allowed" }, 405);
});
