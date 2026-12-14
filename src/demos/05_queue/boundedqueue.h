#pragma once
#include <QQueue>
#include <QList>
#include <utility>

inline constexpr int DeviceQueueCapacity = 300;

// 仅封装“保留最新 300 条”；同步由拥有两队列的消费者统一负责。
// 满时淘汰最旧项，不等待空位；剩余项仍按 FIFO 取出。
template<class T>
class DropOldestQueue
{
public:
    bool push(T value)
    {
        const bool dropped = items_.size() == DeviceQueueCapacity;
        if (dropped) items_.dequeue();
        items_.enqueue(std::move(value));
        return dropped;
    }
    T pop() { return items_.dequeue(); } // 调用者必须先检查非空。
    QList<T> take(int limit)
    {
        QList<T> batch;
        const int count = qMin(qMax(0, limit), size());
        batch.reserve(count);
        for (int i = 0; i < count; ++i) batch.append(pop());
        return batch;
    }
    bool empty() const { return items_.isEmpty(); }
    int size() const { return int(items_.size()); }
    int clear() { const int count = size(); items_.clear(); return count; }
private:
    QQueue<T> items_;
};
