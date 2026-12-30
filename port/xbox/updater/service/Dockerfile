FROM python:3.14-slim-bookworm
COPY updates.py /updates.py
USER 1000:1000
ENV UPDATES_DATA=/data UPDATES_KEYS=/keys PYTHONUNBUFFERED=1
EXPOSE 8360
HEALTHCHECK --interval=30s --timeout=5s CMD ["python", "-c", "import urllib.request; urllib.request.urlopen('http://127.0.0.1:8360/health', timeout=4)"]
ENTRYPOINT ["python", "/updates.py"]
CMD ["serve"]
