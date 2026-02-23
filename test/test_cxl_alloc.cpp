#include <iostream>
#include "msg_queue.hpp"
using namespace std;
rosin::ThreadSafeQueue msg_q;

void f(){
    msg_q.enqueue(nullptr);
}

int main()
{
    
    // msg_q.enqueue(NULL);
    rosin::QueueMessage msg;
    f();
    msg_q.dequeue(msg);
    if (msg.data) printf("Not NULL\n");
    else printf("NULL\n");

    return 0;
}