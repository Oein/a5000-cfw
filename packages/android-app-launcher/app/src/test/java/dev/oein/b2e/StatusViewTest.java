package dev.oein.b2e;

/** Host test of the screen text. Run: see README "Build" (plain main, like GuardStatusTest). */
public final class StatusViewTest {
    private static int bad;
    private static void is(String name, String want, String got) {
        boolean ok = want.equals(got);
        System.out.println((ok ? "PASS " : "FAIL ") + name + (ok ? "" : ": '" + got + "' instead of '" + want + "'"));
        if (!ok) bad++;
    }
    private static CamState stock() {
        CamState s = new CamState();
        s.cardPresent = s.payloadOk = s.uiPayload = s.resyncPayload = s.usbModeOk = true;
        s.usbMode = "MTP";
        return s;
    }
    private static CamState up() {
        CamState s = stock();
        s.guardLoaded = s.guardActive = s.guardOwnsCard = s.resyncDone = s.uiRunning = true;
        s.guardState = "UP";
        return s;
    }
    private static StatusView v(CamState s) { return StatusView.of(s, StatusView.Phase.IDLE, false, ""); }

    private static void guardRow(String name, CamState s, String value, int color) {
        StatusView.Row row = v(s).rows.get(2);
        is(name + ": value", value, row.value);
        is(name + ": color", Integer.toHexString(color), Integer.toHexString(row.color));
    }

    public static void main(String[] a) {
        CamState s;
        is("reading", "확인 중", v(null).headline);
        is("stock", "꺼져 있음 (순정)", v(stock()).headline);
        is("stock: ui row", "로딩 안 됨", v(stock()).rows.get(3).value);
        is("stock: keys", "[가운데] 시작    [MENU] 닫기", v(stock()).keys);
        is("up", "실행 중", v(up()).headline);
        is("up: ui row", "로딩됨", v(up()).rows.get(3).value);
        s = stock(); s.launcherBusy = true;
        is("busy", "로딩 중", v(s).headline); is("busy: ui row", "로딩 중", v(s).rows.get(3).value);
        is("busy: no start", "[MENU] 닫기", v(s).keys);
        s.launchStage = "2/4 guard";
        guardRow("guard module absent", s, "꺼짐", StatusView.OFF);
        s.guardLoaded = true;
        guardRow("guard module loading", s, "시작 중", StatusView.BUSY);
        is("guard loading: no start", "[MENU] 닫기", v(s).keys);
        s.lastExit = 1;
        guardRow("previous boot failure", s, "시작 중", StatusView.BUSY);
        is("previous boot failure stays visible", "지난 실행: 시작 실패, 순정 유지", v(s).last);
        s.lastThisBoot = true;
        guardRow("current boot failure", s, "실패", StatusView.BAD);
        s.lastThisBoot = false;
        s.lastExit = -1;
        s.launchStage = "2/4 fail-power";
        guardRow("terminal stage with lock still present", s, "실패", StatusView.BAD);
        s.launchStage = "2/4 guard";
        s.launcherBusy = false;
        guardRow("inactive resident guard after launch", s, "실패", StatusView.BAD);
        is("inactive resident guard: no start", "[MENU] 닫기", v(s).keys);
        s = up();
        s.launcherBusy = true;
        s.launchStage = "2/4 guard";
        guardRow("engaged guard while stage catches up", s, "켜짐", StatusView.OK);
        s.guardState = "DETACHED"; s.guardOwnsCard = false;
        guardRow("card ownership lost while starting", s, "카드 끊김", StatusView.BAD);
        s = stock(); s.launcherBusy = true;
        s.launchStage = "3/4 settings";
        is("busy: settings stage", "3/4 설정 불러오는 중", v(s).next);
        s.launchStage = "4/4 ui";
        is("busy: UI stage", "4/4 커스텀 UI 로딩 중", v(s).next);
        s.launchStage = "4/4 nonsense";
        is("busy: unknown stage", "끝날 때까지 기다려 주세요", v(s).next);
        s.launcherBusy = false;
        is("idle ignores old stage", "가운데 버튼을 누르세요", v(s).next);
        s = up(); s.resyncDone = false; is("resync pending", "실행 중 (설정 적용 대기)", v(s).headline);
        s = up(); s.guardState = "AWAY"; is("card away", "카드가 빠졌습니다", v(s).headline);
        s = up(); s.guardState = "DETACHED"; s.guardOwnsCard = false; is("detached", "카드 연결 끊김", v(s).headline);
        s = up(); s.uiRunning = false; is("guard only", "일부만 실행됨", v(s).headline);
        s = stock(); s.guardLoaded = true; is("inert guard", "시작 실패", v(s).headline); is("inert: no start", "[MENU] 닫기", v(s).keys);
        s = stock(); s.cardPresent = s.payloadOk = false; is("no card", "카드 없음", v(s).headline);
        s = stock(); s.payloadOk = false; s.payloadDetail = "EMUNAND.KO 손상됨"; is("bad file", "EMUNAND.KO 손상됨", v(s).next);
        s = stock(); s.usbMode = "Mass Storage"; s.usbModeOk = false;
        is("usb mode", "USB 연결 설정을 MTP로 바꾸세요", v(s).next); is("usb mode: no start", "[MENU] 닫기", v(s).keys);
        s = stock(); s.rootProblem = "x"; is("no root", "시작할 수 없음", v(s).headline);
        s = stock(); s.lastExit = 0; is("earlier run", "지난 실행: 정상", v(s).last);
        s = stock(); s.lastExit = 1; s.lastReason = "FAIL x"; s.lastThisBoot = true; is("failed run", "이번 결과: 시작 실패, 순정 유지\nFAIL x", v(s).last);
        StatusView posted = StatusView.of(stock(), StatusView.Phase.POSTED, false, "");
        is("start posted", "준비 중", posted.headline);
        is("start posted: no actions", "", posted.keys);
        StatusView armed = StatusView.of(stock(), StatusView.Phase.ARMED, false, "");
        is("armed", "반셔터를 누르면 시작합니다", armed.next);
        is("armed: start or cancel", "[반셔터] 시작    [다른 버튼] 취소", armed.keys);
        is("cancel returns to idle actions", "[가운데] 시작    [MENU] 닫기", v(stock()).keys);
        is("cancel keeps stock with no launch result", "", v(stock()).last);
        s = stock(); s.guardLoaded = s.guardActive = s.guardOwnsCard = true;
        s.launcherBusy = true;
        s.launchStage = "3/4 wait";
        is("foreground settings wait", "촬영 화면에서 설정을 불러옵니다", v(s).next);
        s.launchStage = "4/4 wait";
        is("foreground UI wait", "촬영 화면에서 설정을 불러옵니다", v(s).next);
        s.launcherBusy = false; s.uiRunning = s.resyncDone = true;
        is("ready after wait", "실행 중", v(s).headline);
        s.uiRunning = false; s.uiStopped = true;
        is("stopped after ready", "종료됨", v(s).rows.get(3).value);
        is("partial launcher failure", "시작 도중 실패. 껐다 켜세요", StatusView.exitText(2));
        is("custom UI failure", "우리 UI 로딩 실패", StatusView.exitText(3));
        is("resync failure", "설정 적용 실패. 순정 메뉴에서 설정을 바꾸지 마세요", StatusView.exitText(4));
        is("resync pending result", "정상 (설정 적용은 촬영 화면에서 완료)", StatusView.exitText(5));
        is("message wins", "m", StatusView.of(stock(), StatusView.Phase.IDLE, false, "m").next);
        System.out.println(bad == 0 ? "all passed" : bad + " FAILED");
        if (bad != 0) System.exit(1);
    }
}
