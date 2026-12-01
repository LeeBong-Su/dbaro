// ERD 배치 저장: 저장소(키·저장·지우기·개수 제한)와 ErdView의 배치 되살리기·끌어 옮김 알림
#include "core/ErdLayoutStore.h"
#include "ui/ErdView.h"

#include <QApplication>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

class ErdLayoutTest : public QObject
{
    Q_OBJECT

private:
    static QList<ErdTable> model()
    {
        ErdTable dept;
        dept.name = QStringLiteral("DEPT");
        dept.type = QStringLiteral("TABLE");
        dept.columns = {{QStringLiteral("DEPT_ID"), QStringLiteral("NUMBER"), {}, false, true, false}};
        ErdTable emp;
        emp.name = QStringLiteral("EMP");
        emp.type = QStringLiteral("TABLE");
        emp.columns = {{QStringLiteral("EMP_ID"), QStringLiteral("NUMBER"), {}, false, true, false},
                       {QStringLiteral("DEPT_ID"), QStringLiteral("NUMBER"), {}, true, false, true}};
        emp.foreignKeys = {{QStringLiteral("EMP_DEPT_FK"), {QStringLiteral("DEPT_ID")}, {}, QStringLiteral("DEPT"), {QStringLiteral("DEPT_ID")}}};
        ErdTable log;
        log.name = QStringLiteral("AUDIT_LOG");
        log.type = QStringLiteral("TABLE");
        log.columns = {{QStringLiteral("ID"), QStringLiteral("NUMBER"), {}, false, true, false}};
        return {dept, emp, log};
    }

private slots:
    void keys()
    {
        const QString all = ErdLayoutStore::key(QStringLiteral("c1"), QStringLiteral("HR"), 0, {});
        QCOMPARE(all, QStringLiteral("c1|HR|0"));
        QVERIFY(ErdLayoutStore::key(QStringLiteral("c1"), QStringLiteral("HR"), 1, {}) != all);
        QVERIFY(ErdLayoutStore::key(QStringLiteral("c2"), QStringLiteral("HR"), 0, {}) != all);
        // 고른 테이블은 순서와 상관없이 같은 키
        const QString some = ErdLayoutStore::key(QStringLiteral("c1"), QStringLiteral("HR"), 0, {QStringLiteral("EMP"), QStringLiteral("DEPT")});
        QCOMPARE(ErdLayoutStore::key(QStringLiteral("c1"), QStringLiteral("HR"), 0, {QStringLiteral("DEPT"), QStringLiteral("EMP")}), some);
        QVERIFY(some != all);
        QVERIFY(some.startsWith(all + QStringLiteral("|only:")));
    }

    void saveLoadRemove()
    {
        QTemporaryDir dir;
        const ErdLayoutStore store(dir.filePath(QStringLiteral("sub/erd-layouts.json")));
        const QString key = ErdLayoutStore::key(QStringLiteral("c1"), QStringLiteral("HR"), 0, {});
        QVERIFY(store.load(key).isEmpty()); // 파일이 아직 없다

        const QHash<QString, QPointF> positions{{QStringLiteral("EMP"), {120.5, -40}}, {QStringLiteral("사원"), {0, 300.5}}};
        QVERIFY(store.save(key, positions));
        QCOMPARE(store.load(key), positions);

        const QString other = ErdLayoutStore::key(QStringLiteral("c2"), QStringLiteral("HR"), 0, {});
        QVERIFY(store.save(other, {{QStringLiteral("X"), {1, 2}}}));
        QVERIFY(store.remove(key));
        QVERIFY(store.load(key).isEmpty());
        QCOMPARE(store.load(other).size(), 1);

        // 지운 연결의 배치는 모두 지운다
        QVERIFY(store.save(ErdLayoutStore::key(QStringLiteral("c2"), QStringLiteral("HR"), 2, {}), {{QStringLiteral("Y"), {3, 4}}}));
        QVERIFY(store.removeConnection(QStringLiteral("c2")));
        QVERIFY(store.load(other).isEmpty());
        QVERIFY(store.load(ErdLayoutStore::key(QStringLiteral("c2"), QStringLiteral("HR"), 2, {})).isEmpty());
    }

    void keepsOnlyTheNewestLayouts()
    {
        QTemporaryDir dir;
        const ErdLayoutStore store(dir.filePath(QStringLiteral("erd-layouts.json")));
        const int count = ErdLayoutStore::kMaxLayouts + 5;
        for (int i = 0; i < count; ++i)
            QVERIFY(store.save(ErdLayoutStore::key(QStringLiteral("c"), QStringLiteral("S%1").arg(i), 0, {}), {{QStringLiteral("T"), {1, 1}}}));
        int kept = 0;
        for (int i = 0; i < count; ++i)
            kept += store.load(ErdLayoutStore::key(QStringLiteral("c"), QStringLiteral("S%1").arg(i), 0, {})).isEmpty() ? 0 : 1;
        QCOMPARE(kept, ErdLayoutStore::kMaxLayouts);
        QVERIFY(!store.load(ErdLayoutStore::key(QStringLiteral("c"), QStringLiteral("S%1").arg(count - 1), 0, {})).isEmpty());
    }

    void appliesSavedPositions()
    {
        ErdView view;
        view.setModel(QStringLiteral("HR"), model());
        QCOMPARE(view.positions().size(), 3);

        QVERIFY(!view.applyPositions({{QStringLiteral("NOT_THERE"), {5, 5}}})); // 아는 테이블이 없으면 그대로

        // AUDIT_LOG는 저장한 뒤에 생긴 테이블: 놓인 테이블들 아래로
        const QPointF dept(1000, 500);
        const QPointF emp(1400, 520);
        QVERIFY(view.applyPositions({{QStringLiteral("DEPT"), dept}, {QStringLiteral("EMP"), emp}, {QStringLiteral("GONE"), {0, 0}}}));
        QCOMPARE(view.tablePosition(QStringLiteral("DEPT")), dept);
        QCOMPARE(view.tablePosition(QStringLiteral("EMP")), emp);
        const QPointF log = view.tablePosition(QStringLiteral("AUDIT_LOG"));
        QCOMPARE(log.x(), dept.x());
        QVERIFY2(log.y() > emp.y() + 40, qPrintable(QStringLiteral("AUDIT_LOG at %1, %2").arg(log.x()).arg(log.y())));

        // 되살린 배치를 그대로 돌려준다
        const QHash<QString, QPointF> now = view.positions();
        QCOMPARE(now.value(QStringLiteral("DEPT")), dept);
        QCOMPARE(now.value(QStringLiteral("AUDIT_LOG")), log);
    }

    void reloadAndCloseWithASelectedTable()
    {
        // 테이블을 고른 채 다시 읽거나(Refresh) 탭을 닫아도 죽지 않는다 (지운 선 목록을 읽던 버그)
        for (int round = 0; round < 20; ++round) {
            auto *view = new ErdView;
            view->setModel(QStringLiteral("HR"), model());
            QVERIFY(view->focusTable(QStringLiteral("EMP")));
            view->setModel(QStringLiteral("HR"), model());
            QVERIFY(view->focusTable(QStringLiteral("DEPT")));
            delete view;
        }
    }

    void draggingATableReportsTheEdit()
    {
        ErdView view;
        view.resize(900, 600);
        view.setAttribute(Qt::WA_DontShowOnScreen);
        view.show();
        view.setModel(QStringLiteral("HR"), model());
        view.applyPositions({{QStringLiteral("DEPT"), {0, 0}}, {QStringLiteral("EMP"), {400, 0}}, {QStringLiteral("AUDIT_LOG"), {0, 300}}});
        view.setTransform(QTransform());
        view.centerOn(200, 100);
        QSignalSpy edited(&view, &ErdView::layoutEdited);

        const QPoint start = view.mapFromScene(QPointF(40, 10)); // DEPT 머리글
        QWidget *viewport = view.viewport();
        QTest::mousePress(viewport, Qt::LeftButton, {}, start);
        QTest::mouseRelease(viewport, Qt::LeftButton, {}, start); // 누르기만 하고 놓음 → 옮기지 않음
        QCOMPARE(edited.count(), 0);

        QTest::mousePress(viewport, Qt::LeftButton, {}, start);
        for (int step = 1; step <= 5; ++step) {
            QMouseEvent move(QEvent::MouseMove, QPointF(start + QPoint(step * 10, step * 8)), viewport->mapToGlobal(QPointF(start + QPoint(step * 10, step * 8))),
                             Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(viewport, &move);
        }
        QTest::mouseRelease(viewport, Qt::LeftButton, {}, start + QPoint(50, 40));
        QCOMPARE(edited.count(), 1);
        QCOMPARE(view.tablePosition(QStringLiteral("DEPT")), QPointF(50, 40));
    }
};

QTEST_MAIN(ErdLayoutTest)
#include "ErdLayoutTest.moc"
