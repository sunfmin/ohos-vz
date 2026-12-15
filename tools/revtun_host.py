"""Host side of revtun: pair local clients with connections the guest opens.

    revtun_host.py CLIENT_PORT AGENT_PORT

Clients (hdc) connect to 127.0.0.1:CLIENT_PORT. The guest's revtun agent
connects to AGENT_PORT on any address and waits; each client is paired with
the next waiting agent connection and bytes are copied both ways.
"""
import asyncio
import sys


async def pipe(r, w):
    try:
        while data := await r.read(65536):
            w.write(data)
            await w.drain()
    except (ConnectionError, OSError):
        pass
    finally:
        w.close()


async def main():
    client_port, agent_port = int(sys.argv[1]), int(sys.argv[2])
    # Newest first: an agent left over from a VM that has since stopped stays
    # queued (nothing reads idle connections), so never prefer the oldest.
    idle: asyncio.LifoQueue = asyncio.LifoQueue()

    async def on_agent(r, w):
        print(f"agent connected from {w.get_extra_info('peername')}", flush=True)
        await idle.put((r, w))

    async def on_client(cr, cw):
        ar, aw = await idle.get()
        print("client paired with agent", flush=True)
        await asyncio.gather(pipe(cr, aw), pipe(ar, cw))

    agents = await asyncio.start_server(on_agent, "0.0.0.0", agent_port)
    clients = await asyncio.start_server(on_client, "127.0.0.1", client_port)
    print(f"clients on 127.0.0.1:{client_port}, agents on :{agent_port}", flush=True)
    async with agents, clients:
        await asyncio.gather(agents.serve_forever(), clients.serve_forever())


asyncio.run(main())
