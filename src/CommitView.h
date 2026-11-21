#pragma once

#include <QFont>
#include <QStyledItemDelegate>
#include <QTableView>

class CommitModel;

class CommitView : public QTableView {
    Q_OBJECT
public:
    explicit CommitView(QWidget* parent = nullptr);
    int hoverRow() const { return m_hover; }
    void setHeadHash(const QByteArray& h) { m_head = h; }
    const QByteArray& headHash() const { return m_head; }

protected:
    void mouseMoveEvent(QMouseEvent* e) override;
    void leaveEvent(QEvent* e) override;

private:
    void updateRow(int row);
    int m_hover = -1;
    QByteArray m_head;
};

class CommitDelegate : public QStyledItemDelegate {
public:
    CommitDelegate(CommitModel* model, CommitView* view);
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& opt, const QModelIndex& index) const override;
    void updateMetrics(const QFont& font);
    int rowHeight() const { return m_rowH; }

private:
    qreal paintGraph(QPainter* p, const QRect& r, int row) const;
    qreal paintRefs(QPainter* p, const QRect& r, int row, qreal x, qreal limit) const;
    void paintSubject(QPainter* p, const QRect& r, int row, qreal x) const;
    void paintAuthor(QPainter* p, const QRect& r, int row) const;

    CommitModel* m_model;
    CommitView* m_view;
    QFont m_font, m_italic, m_badgeFont, m_mono, m_avatarFont;
    int m_rowH = 26;
    qreal m_laneW = 14;
    qreal m_nodeR = 4;
    qreal m_lineW = 1.8;
};
