from influxdb_client import InfluxDBClient # type: ignore
import os

client = InfluxDBClient(
    url=os.getenv("INFLUX_URL"),
    token=os.getenv("INFLUX_TOKEN"),
    org=os.getenv("INFLUX_ORG")
)

query_api = client.query_api()


def get_latest_sensor_data():
    bucket = os.getenv("INFLUX_BUCKET", "sensors")

    query = f"""
    from(bucket: "{bucket}")
    |> range(start: -10m)
    |> filter(fn: (r) => r._measurement == "sensor_data")
    |> last()
    """

    result = query_api.query(org=os.getenv("INFLUX_ORG"), query=query)

    data = {}

    for table in result:
        for record in table.records:
            data[record.get_field()] = record.get_value()

    return data