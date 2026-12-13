# Build from repository root:
#   docker build -f bridge/Dockerfile -t a3ds-bridge .
FROM python:3.12-slim

RUN apt-get update \
    && apt-get install -y --no-install-recommends ffmpeg \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY bridge/requirements.txt /app/requirements.txt
RUN pip install --no-cache-dir -r /app/requirements.txt

COPY bridge/src /app/src
COPY shared /shared

ENV PYTHONPATH=/app/src:/shared/python
ENV A3DS_LISTEN_HOST=0.0.0.0
ENV A3DS_LISTEN_PORT=8005
ENV A3DS_Y700_WS=ws://127.0.0.1:8000

EXPOSE 8005

CMD ["python", "-m", "a3ds_bridge.main"]
