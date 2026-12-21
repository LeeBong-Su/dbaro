package dbaro.engine

import dbaro.engine.exec.Jobs
import dbaro.engine.exec.Parameters
import java.time.LocalDateTime
import java.time.ZoneOffset
import java.time.ZonedDateTime
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull

/** 파라미터 단위 표시, cron 식의 다음 때, MySQL 이벤트의 다음 실행 (DB 없이) */
class OpsToolsTest {
    @Test
    fun formatsPostgresUnitsLikePostgres() {
        assertEquals("128MB", Parameters.formatUnit("16384", "8kB"))
        assertEquals("4MB", Parameters.formatUnit("4096", "kB"))
        assertEquals("2GB", Parameters.formatUnit("2048", "MB"))
        assertEquals("1kB", Parameters.formatUnit("1024", "B"))
        assertEquals("1000kB", Parameters.formatUnit("1000", "kB"))
        assertEquals("1min", Parameters.formatUnit("60", "s"))
        assertEquals("1s", Parameters.formatUnit("1000", "ms"))
        assertEquals("200ms", Parameters.formatUnit("200", "ms"))
        assertEquals("0", Parameters.formatUnit("0", "ms"))
        assertEquals("-1", Parameters.formatUnit("-1", "kB"))
        assertEquals("on", Parameters.formatUnit("on", null))
    }

    private fun utc(text: String): ZonedDateTime = LocalDateTime.parse(text).atZone(ZoneOffset.UTC)

    @Test
    fun findsTheNextTimeOfACronExpression() {
        assertEquals(utc("2026-12-22T03:00"), Jobs.Cron.next("0 3 * * *", utc("2026-12-21T10:15:30")))
        assertEquals(utc("2026-12-21T10:15"), Jobs.Cron.next("*/15 * * * *", utc("2026-12-21T10:14")))
        assertEquals(utc("2026-12-21T10:30"), Jobs.Cron.next("*/15 * * * *", utc("2026-12-21T10:15")))
        assertEquals(utc("2026-12-21T11:00"), Jobs.Cron.next("@hourly", utc("2026-12-21T10:15")))
        // 2026-12-21은 월요일
        assertEquals(utc("2026-12-21T02:30"), Jobs.Cron.next("30 2 * * MON", utc("2026-12-20T23:00")))
        assertEquals(utc("2026-12-28T02:30"), Jobs.Cron.next("30 2 * * 1", utc("2026-12-21T02:30")))
        // 일과 요일을 둘 다 정하면 어느 하나
        assertEquals(utc("2026-12-28T09:00"), Jobs.Cron.next("0 9 1 * 1", utc("2026-12-21T10:00")))
        assertEquals(utc("2027-01-01T12:00"), Jobs.Cron.next("0 12 * JAN,FEB *", utc("2026-12-21T10:00")))
        assertEquals(utc("2026-02-28T00:00"), Jobs.Cron.next("0 0 $ * *", utc("2026-02-10T00:00")))
        assertEquals(utc("2026-12-21T10:20"), Jobs.Cron.next("5-25/5 10 * * *", utc("2026-12-21T10:16")))
        assertEquals(utc("2026-12-27T00:00"), Jobs.Cron.next("0 0 * * 7", utc("2026-12-21T00:00")))
        assertNull(Jobs.Cron.next("30 seconds", utc("2026-12-21T10:00")))
        assertNull(Jobs.Cron.next("61 * * * *", utc("2026-12-21T10:00")))
        assertNull(Jobs.Cron.next("0 0 31 2 *", utc("2026-12-21T10:00")))
    }

    private fun at(text: String) = LocalDateTime.parse(text)

    @Test
    fun findsTheNextRunOfARecurringEvent() {
        assertEquals(at("2026-12-22T03:00"), Jobs.nextEventRun(at("2026-01-01T03:00"), "1", "DAY", null, at("2026-12-21T10:00")))
        assertEquals(at("2026-12-21T03:00"), Jobs.nextEventRun(at("2026-01-01T03:00"), "1", "DAY", null, at("2026-12-21T02:59:59")))
        assertEquals(at("2026-02-28T00:00"), Jobs.nextEventRun(at("2026-01-31T00:00"), "1", "MONTH", null, at("2026-02-15T00:00")))
        assertEquals(at("2026-04-01T00:00"), Jobs.nextEventRun(at("2026-01-01T00:00"), "1", "QUARTER", null, at("2026-01-01T00:00")))
        assertEquals(at("2026-01-01T03:00"), Jobs.nextEventRun(at("2026-01-01T00:00"), "1:30", "HOUR_MINUTE", null, at("2026-01-01T02:00")))
        assertEquals(at("2026-01-02T12:00"), Jobs.nextEventRun(at("2026-01-01T00:00"), "'1 12'", "DAY_HOUR", null, at("2026-01-01T00:00")))
        assertEquals(at("2026-01-08T00:00"), Jobs.nextEventRun(at("2026-01-01T00:00"), "1", "WEEK", null, at("2026-01-03T00:00")))
        // 아직 시작 전이면 시작할 때, 끝난 뒤면 없다
        assertEquals(at("2027-01-01T00:00"), Jobs.nextEventRun(at("2027-01-01T00:00"), "1", "HOUR", null, at("2026-12-21T00:00")))
        assertNull(Jobs.nextEventRun(at("2026-01-01T00:00"), "1", "DAY", at("2026-06-01T00:00"), at("2026-12-21T00:00")))
        assertNull(Jobs.nextEventRun(at("2026-01-01T00:00"), "1", "FORTNIGHT", null, at("2026-12-21T00:00")))
    }
}
