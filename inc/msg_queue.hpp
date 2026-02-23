#pragma once

#include <queue>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <iostream>
#include <functional>
#include <vector>
#include <any>
#include <Poco/Thread.h>
#include <Poco/Mutex.h>
#include <Poco/Condition.h>
#include <Poco/Notification.h>
#include <Poco/AutoPtr.h>
#include <Poco/NotificationQueue.h>
#include "blockingconcurrentqueue.h"

namespace rosin{
// struct QueueMessage {
//     int producer_id;
//     // std::any data;
//     void* data;
// };

// class ThreadSafeQueue {
// public:
//     void enqueue(const QueueMessage& msg);
//     bool dequeue(int producer_id, QueueMessage& msg);
//     bool empty() const;

// private:
//     mutable std::mutex mtx;
//     std::condition_variable cond;
//     std::queue<QueueMessage> queue;
// };


// class QueueMessage : public Poco::Notification {
// public:
//     QueueMessage() : data(NULL) {}
//     QueueMessage(void* data) : data(data) {}
//     void* getData() const { return data; }
//     void* data;
// // protected:
// //     ~QueueMessage() {}

// // private:
    
// };

// class ThreadSafeQueue {
// public:
//     ThreadSafeQueue() {}
//     ~ThreadSafeQueue() {}

//     void enqueue(void* data);
//     bool dequeue(QueueMessage& msg);

// private:
//     Poco::NotificationQueue _queue;
// };

class QueueMessage {
public:
    QueueMessage() : data(NULL) {}
    QueueMessage(void* data) : data(data) {}
    void* getData() const { return data; }
    void* data;    
};

class ThreadSafeQueue {
public:
    ThreadSafeQueue() {}
    ~ThreadSafeQueue() {}

    void enqueue(void* data);
    bool dequeue(QueueMessage& msg);

private:
    // Poco::NotificationQueue _queue;
    moodycamel::BlockingConcurrentQueue<QueueMessage> _queue;
};



}
