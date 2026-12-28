#pragma once

#include <QDialog>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QPlainTextEdit;
class QPushButton;
class QLabel;
class QLineEdit;
class QSpinBox;

// AI 도우미 설정: API 키(자격 증명 관리자), 모델, effort, API 주소, 조회 결과 보내기·행 수, 개인 정보 가리기, 금액 한도와
// 이번 달에 쓴 금액, 실행 전 묻기, 대화 저장.
class AiSettingsDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AiSettingsDialog(QWidget *parent = nullptr);

private:
    void save();
    void editColumns(); // 가릴 컬럼 이름 목록

    QLineEdit *m_key = nullptr;
    QLabel *m_keyState = nullptr;
    QComboBox *m_model = nullptr;
    QComboBox *m_effort = nullptr;
    QLineEdit *m_baseUrl = nullptr;
    QCheckBox *m_sendRows = nullptr;
    QSpinBox *m_maxRows = nullptr;
    QCheckBox *m_mask = nullptr;
    QPushButton *m_columnsButton = nullptr;
    QStringList m_columns;
    QDoubleSpinBox *m_questionLimit = nullptr;
    QDoubleSpinBox *m_monthLimit = nullptr;
    QCheckBox *m_ask = nullptr;
    QCheckBox *m_saveChats = nullptr;
};

// 가릴 컬럼 이름을 한 줄에 하나씩 고치는 창 (SensitiveData의 규칙). 이름을 넣어 가려지는지 바로 볼 수 있다.
class SensitiveColumnsDialog : public QDialog
{
    Q_OBJECT

public:
    explicit SensitiveColumnsDialog(const QStringList &columns, QWidget *parent = nullptr);

    QStringList columns() const; // 빈 줄을 뺀 것
    QPlainTextEdit *edit() const { return m_edit; }

private:
    void check();

    QPlainTextEdit *m_edit = nullptr;
    QLineEdit *m_try = nullptr;
    QLabel *m_result = nullptr;
};
