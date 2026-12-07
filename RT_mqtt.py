#!/usr/bin/env python3
"""
RT_mqtt.py - Medição de Round-Trip Time (RTT) de aplicação e integridade de payload.

Fluxo:
  1. Nó 1 publica payload "aaaaa" no tópico de ida ('sensor/ping').
  2. Nó Leitor recebe em 'sensor/ping' e devolve o mesmo payload em 'sensor/pong'.
  3. Nó 1 recebe em 'sensor/pong', valida se o payload é idêntico e calcula o RTT (ms).
"""

import argparse
import csv
import threading
import time
import paho.mqtt.client as mqtt

PAYLOAD_ESPERADO = "aaaaa"
TOPICO_IDA = "sensor/ping"
TOPICO_VOLTA = "sensor/pong"


def save_rt_csv(rows, filename):
    fields = ["id", "qos", "payload_sent", "payload_recv", "identical", "rtt_ms"]
    with open(filename, "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        writer.writerows(rows)
    print(f"[Nó 1] Resultados RT gravados em '{filename}' ({len(rows)} linhas)", flush=True)


def iniciar_leitor(host, port, qos, stop_event):
    """Nó Leitor: escuta em TOPICO_IDA e devolve o mesmo payload em TOPICO_VOLTA."""
    ready = threading.Event()

    def on_connect(client, userdata, flags, reason_code, properties):
        if reason_code == 0:
            client.subscribe(TOPICO_IDA, qos=qos)
            print(f"[Leitor RT] Pronto. A escutar '{TOPICO_IDA}' -> responder em '{TOPICO_VOLTA}' (QoS {qos})", flush=True)
            ready.set()
        else:
            print(f"[Leitor RT] Erro na ligação: {reason_code}", flush=True)

    def on_message(client, userdata, msg):
        client.publish(TOPICO_VOLTA, msg.payload, qos=qos)

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"rt-leitor-{int(time.time())}")
    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(host, port, keepalive=60)
    client.loop_start()
    ready.wait(timeout=5.0)

    try:
        while not stop_event.is_set():
            time.sleep(0.1)
    except KeyboardInterrupt:
        pass
    finally:
        client.loop_stop()
        client.disconnect()
        print("[Leitor RT] Encerrado.", flush=True)


def executar_no1(host, port, qos, count, interval, output):
    """Nó 1: envia 'aaaaa', aguarda a resposta do leitor, valida o payload e calcula o RTT."""
    connected = threading.Event()
    pong_event = threading.Event()
    dados_resposta = {"payload": None, "t_recv": None}

    def on_connect(client, userdata, flags, reason_code, properties):
        if reason_code == 0:
            client.subscribe(TOPICO_VOLTA, qos=qos)
            print(f"[Nó 1] Ligado ao broker {host}:{port} (QoS {qos})", flush=True)
            connected.set()
        else:
            print(f"[Nó 1] Erro na ligação: {reason_code}", flush=True)

    def on_message(client, userdata, msg):
        dados_resposta["t_recv"] = time.perf_counter()
        dados_resposta["payload"] = msg.payload.decode("utf-8", errors="replace")
        pong_event.set()

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"rt-no1-{int(time.time())}")
    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(host, port, keepalive=60)
    client.loop_start()

    if not connected.wait(timeout=5.0):
        client.loop_stop()
        raise SystemExit("[Nó 1] Não foi possível ligar ao broker MQTT.")

    time.sleep(0.2)
    rtts = []
    rows = []
    identicos = 0

    for i in range(1, count + 1):
        pong_event.clear()
        dados_resposta["payload"] = None
        dados_resposta["t_recv"] = None

        t_send = time.perf_counter()
        client.publish(TOPICO_IDA, PAYLOAD_ESPERADO.encode("utf-8"), qos=qos)

        if pong_event.wait(timeout=5.0):
            rtt_ms = (dados_resposta["t_recv"] - t_send) * 1000.0
            recebido = dados_resposta["payload"]
            igual = (recebido == PAYLOAD_ESPERADO)
            if igual:
                identicos += 1
            rtts.append(rtt_ms)
            estado = "IDÊNTICO" if igual else f"DIFERENTE ('{recebido}')"
            print(f"[Nó 1] Pacote {i}/{count}: enviado='{PAYLOAD_ESPERADO}' | "
                  f"recebido='{recebido}' [{estado}] | RTT = {rtt_ms:.3f} ms", flush=True)
            rows.append({
                "id": i,
                "qos": qos,
                "payload_sent": PAYLOAD_ESPERADO,
                "payload_recv": recebido,
                "identical": igual,
                "rtt_ms": f"{rtt_ms:.3f}",
            })
        else:
            print(f"[Nó 1] Pacote {i}/{count}: TIMEOUT (sem resposta do leitor)", flush=True)
            rows.append({
                "id": i,
                "qos": qos,
                "payload_sent": PAYLOAD_ESPERADO,
                "payload_recv": "",
                "identical": False,
                "rtt_ms": "",
            })

        if i < count:
            time.sleep(interval)

    client.loop_stop()
    client.disconnect()

    save_rt_csv(rows, output)
    print("\n--- Resumo Round-Trip MQTT ---", flush=True)
    if rtts:
        print(f"Pacotes enviados: {count} | Recebidos: {len(rtts)} | Idênticos: {identicos}/{count}", flush=True)
        print(f"RTT (ms): média={sum(rtts)/len(rtts):.3f} | mín={min(rtts):.3f} | máx={max(rtts):.3f}", flush=True)
    else:
        print("Nenhum pacote de resposta recebido.", flush=True)


def main():
    parser = argparse.ArgumentParser(description="Teste de Round-Trip MQTT com payload 'aaaaa'")
    parser.add_argument("--role", choices=["ambos", "leitor", "no1"], default="ambos",
                        help="Papel a executar (omissão: ambos)")
    parser.add_argument("--host", default="localhost", help="IP do broker Mosquitto")
    parser.add_argument("--port", type=int, default=1883, help="Porta do broker")
    parser.add_argument("--qos", type=int, choices=[0, 1, 2], default=1, help="QoS MQTT (0, 1 ou 2)")
    parser.add_argument("--count", type=int, default=5, help="Número de pacotes a enviar")
    parser.add_argument("--interval", type=float, default=0.5, help="Intervalo entre envios (s)")
    parser.add_argument("--output", default=None, help="Ficheiro CSV de saída")
    args = parser.parse_args()

    if args.output is None:
        args.output = f"results_rt_mqtt_qos{args.qos}.csv"

    stop_event = threading.Event()

    if args.role == "leitor":
        iniciar_leitor(args.host, args.port, args.qos, stop_event)
    elif args.role == "no1":
        executar_no1(args.host, args.port, args.qos, args.count, args.interval, args.output)
    else:
        t_leitor = threading.Thread(
            target=iniciar_leitor, args=(args.host, args.port, args.qos, stop_event), daemon=True
        )
        t_leitor.start()
        time.sleep(0.5)
        executar_no1(args.host, args.port, args.qos, args.count, args.interval, args.output)
        stop_event.set()
        t_leitor.join(timeout=2.0)


if __name__ == "__main__":
    main()