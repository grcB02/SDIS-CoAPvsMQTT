#!/usr/bin/env python3
"""
node_receiver_mqtt.py - Recetor (subscritor) MQTT para medir latência unidirecional.

Exemplo:
    python3 node_receiver_mqtt.py --host 192.168.1.10 --qos 1 --output recetor_qos1_85B.csv
"""

import argparse
import csv
import signal
import sys
import time

import paho.mqtt.client as mqtt


def parse_args():
    parser = argparse.ArgumentParser(description="Recetor (subscritor) MQTT para medir latência")
    parser.add_argument("--host", default="localhost", help="endereço do broker MQTT")
    parser.add_argument("--port", type=int, default=1883, help="porta do broker")
    parser.add_argument("--topic", default="sensor/dados", help="tópico a subscrever")
    parser.add_argument("--qos", type=int, choices=[0, 1, 2], default=2,
                        help="QoS da subscrição (0, 1 ou 2)")
    parser.add_argument("--output", default="recetor_mqtt.csv", help="ficheiro CSV de saída")
    return parser.parse_args()


def main():
    args = parse_args()
    rows = []

    def on_connect(client, userdata, flags, reason_code, properties):
        if reason_code == 0:
            print(f"Ligado a {args.host}:{args.port}; a subscrever '{args.topic}' (QoS {args.qos})", flush=True)
            # Subscrever dentro do on_connect: se a ligação cair e voltar, subscreve de novo
            client.subscribe(args.topic, qos=args.qos)
        else:
            print(f"Falha na ligação ao broker: {reason_code}", flush=True)

    def on_message(client, userdata, msg):
        t_recv = time.time()  # registar a hora de chegada logo à cabeça
        try:
            msg_id, t_send, _ = msg.payload.decode("ascii").split(";", 2)
            t_send = float(t_send)
        except ValueError:
            print(f"[aviso] payload com formato inesperado, ignorado: {msg.payload[:30]!r}", flush=True)
            return
        latency_ms = (t_recv - t_send) * 1000
        rows.append({
            "id": msg_id,
            "payload_size": len(msg.payload),
            "qos": msg.qos,  # QoS com que a mensagem foi realmente entregue
            "t_send": f"{t_send:.6f}",
            "t_recv": f"{t_recv:.6f}",
            "latency_ms": f"{latency_ms:.3f}",
        })
        print(f"msg {msg_id}: {len(msg.payload)} B, QoS {msg.qos}, latência {latency_ms:.3f} ms", flush=True)

    # time.time_ns() evita colisões de client_id ao lançar vários recetores em simultâneo
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"recetor-{time.time_ns()}")
    client.on_connect = on_connect
    client.on_message = on_message

    def save_and_exit(sig=None, frame=None):
        client.loop_stop()
        client.disconnect()
        fields = ["id", "payload_size", "qos", "t_send", "t_recv", "latency_ms"]
        with open(args.output, "w", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=fields)
            writer.writeheader()
            writer.writerows(rows)
        print(f"\n{len(rows)} mensagens gravadas em {args.output}", flush=True)

        if rows:
            lat = [float(r["latency_ms"]) for r in rows]
            print(f"Latência (ms): média={sum(lat) / len(lat):.3f}  mín={min(lat):.3f}  máx={max(lat):.3f}", flush=True)
        sys.exit(0)

    signal.signal(signal.SIGINT, save_and_exit)
    signal.signal(signal.SIGTERM, save_and_exit)

    client.connect(args.host, args.port, keepalive=60)
    print("À espera de mensagens... (Ctrl+C para terminar e gravar o CSV)", flush=True)
    client.loop_forever()


if __name__ == "__main__":
    main()