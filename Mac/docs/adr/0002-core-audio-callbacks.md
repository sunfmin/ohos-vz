# Serialize Core Audio buffer access on its callback queues

The block APIs for Audio Queue input and output take a dispatch queue.
Their callbacks receive borrowed buffers. Passing those buffers to a task
on an actor would require copying the data or extending an unsafe lifetime.

Use `audioCallbacks` to make one serial queue per direction. Each port confines
its active queue handle, buffers and timers to that queue. A detached task
disposes of a retired handle so callbacks can finish while Core Audio waits.
Opening a device stays off the main thread and playback can proceed during input setup.
The exception covers only these Core Audio callbacks and their state.
