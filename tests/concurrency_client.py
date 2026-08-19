#!/usr/bin/env python3
import concurrent.futures
import http.client
import sys


port = int(sys.argv[1])
workers = int(sys.argv[2])
requests_per_worker = int(sys.argv[3])


def run_worker(worker_id):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    completed = 0
    try:
        for index in range(requests_per_worker):
            if index % 10 == 0:
                payload = f"worker={worker_id};request={index}".encode()
                connection.request("POST", "/echo", body=payload)
                response = connection.getresponse()
                body = response.read()
                if response.status != 200 or body != payload:
                    raise AssertionError("echo response mismatch")
            else:
                connection.request("GET", "/")
                response = connection.getresponse()
                body = response.read()
                if response.status != 200 or b"Aurora-C HTTP Server" not in body:
                    raise AssertionError("static response mismatch")
            completed += 1
    finally:
        connection.close()
    return completed


with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as executor:
    totals = list(executor.map(run_worker, range(workers)))

expected = workers * requests_per_worker
actual = sum(totals)
assert actual == expected, f"completed {actual}, expected {expected}"
print(f"Concurrent keep-alive test passed: {actual} requests")
