#pragma once

#include "DiffDoc.h"

#include <QAbstractListModel>
#include <QListView>
#include <QStyledItemDelegate>
#include <vector>

class FileListModel : public QAbstractListModel {
    Q_OBJECT
public:
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    void setFiles(std::vector<FileEntry> files);
    const FileEntry& at(int row) const { return m_files[size_t(row)]; }
    int count() const { return int(m_files.size()); }

private:
    std::vector<FileEntry> m_files;
};

class FileList : public QListView {
    Q_OBJECT
public:
    explicit FileList(QWidget* parent = nullptr);
    void setFiles(std::vector<FileEntry> files);
    void setCurrentFile(int row); // sync from the diff view; does not emit fileActivated
    void setRepoRoot(const QString& root) { m_root = root; }
    FileListModel* fileModel() const { return m_model; }
    void refreshMetrics();

signals:
    void fileActivated(int row);
    void historyRequested(const QString& path);

protected:
    void changeEvent(QEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;

private:
    FileListModel* m_model;
    QString m_root;
    bool m_syncing = false;
    bool m_emittedOnPress = false;
};

class FileDelegate : public QStyledItemDelegate {
public:
    explicit FileDelegate(QObject* parent) : QStyledItemDelegate(parent) {}
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& index) const override;
    QSize sizeHint(const QStyleOptionViewItem& opt, const QModelIndex& index) const override;
};
