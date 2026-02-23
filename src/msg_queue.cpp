
#include "msg_queue.hpp"

namespace rosin{

// void ThreadSafeQueue::enqueue(const QueueMessage& msg) {
//     std::lock_guard<std::mutex> lock(mtx);
//     queue.push(msg);
//     cond.notify_one();
// }

// // 出队操作，消费者指定想要的消息的生产者标识符
// bool ThreadSafeQueue::dequeue(int producer_id, QueueMessage& msg) {
//     std::unique_lock<std::mutex> lock(mtx);
//     cond.wait(lock, [this, producer_id]{ return !queue.empty() || queue.front().producer_id == producer_id; });
//     if (queue.empty()) {
//         return false;
//     }
//     msg = std::move(queue.front());
//     // lock.lock();
//     queue.pop();
//     // lock.unlock();
//     return true;
// }

// bool ThreadSafeQueue::empty() const {
//     std::lock_guard<std::mutex> lock(mtx);
//     return queue.empty();
// }



// void ThreadSafeQueue::enqueue(void* data){
//     Poco::AutoPtr<QueueMessage> notification = new QueueMessage(data);
//     _queue.enqueueNotification(notification);
// }

// bool ThreadSafeQueue::dequeue(QueueMessage& msg) {
//     Poco::AutoPtr<Poco::Notification> notification = _queue.waitDequeueNotification();
//     QueueMessage* message = dynamic_cast<QueueMessage*>(notification.get());
//     if (message) {
//         msg.data = message->data;
//         return true;
//     }
//     return false;
// }

void ThreadSafeQueue::enqueue(void* data){
    // Poco::AutoPtr<QueueMessage> notification = new QueueMessage(data);
    // _queue.enqueueNotification(notification);
    QueueMessage msg(data);
    _queue.enqueue(QueueMessage(data));
}

bool ThreadSafeQueue::dequeue(QueueMessage& msg) {
    // Poco::AutoPtr<Poco::Notification> notification = _queue.waitDequeueNotification();
    // QueueMessage* message = dynamic_cast<QueueMessage*>(notification.get());
    // if (message) {
    //     msg.data = message->data;
    //     return true;
    // }
    // return false;
    _queue.wait_dequeue(msg);
    return true;
}



}
